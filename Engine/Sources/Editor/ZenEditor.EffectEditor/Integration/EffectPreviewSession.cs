using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Cook;
using ZenEditor.Effect.Editing;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;
using ZenEditor.Generated.Cpp;
using ZenEditor.Ipc;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;

namespace ZenEditor.EffectEditor.Integration
{
    /// <summary>
    /// ランタイム → エディタの Effect プレビュー指標の受け口(<see cref="RuntimeChannel.On{T}"/> は型ごとに 1 つなので、
    /// 開いている全タブへはここから sessionId で配る)。UI スレッドで通知する。
    /// </summary>
    public sealed class EffectPreviewMessages
    {
        public EffectPreviewMessages(RuntimeChannel channel)
        {
            channel.On<EffectPreviewStatsMsgReader>(msg => Dispatcher.UIThread.Post(() => StatsReceived?.Invoke(msg)));
            channel.On<EffectPreviewSnapshotMsgReader>(msg => Dispatcher.UIThread.Post(() => SnapshotReceived?.Invoke(msg)));
        }

        public event Action<EffectPreviewStatsMsgReader>? StatsReceived;

        /// <summary>粒のスナップショット(属性スプレッドシート)。</summary>
        public event Action<EffectPreviewSnapshotMsgReader>? SnapshotReceived;
    }

    /// <summary>
    /// Effect エディタ 1 タブぶんのプレビュー(EffectSystem.md §6)。ランタイムのプレビューセッション(第 2 窓)をタブの
    /// ビューポート枠へ埋め込み、操作(流し直す / loop / 床)を送り、指標を受けて <see cref="EffectPreviewViewModel"/> へ入れる。
    /// <para>
    /// ライブ: 編集のたびに(軽い検査でエラーが無ければ)メモリ上の中身を一時ファイルへ cook し、同じ AssetId のパスとして
    /// ランタイムへ登録し直す = 保存しなくてもプレビューが変わる(ランタイムは evict → 読み直し → プレビューが流し直す)。
    /// 値だけの編集はシェーダのプロセス内キャッシュに当たるので速い。タブを閉じたら保存済みの cook 結果の登録へ戻す。
    /// レベルに置いた同じ Effect も一時的に編集中の中身で動く(意図どおり: 見ながら調整できる)。
    /// </para>
    /// <para>
    /// 寿命: cook はバックグラウンドで走るので、終わった時点でセッションが閉じている・Live が切られている・中身が先へ進んでいる
    /// ことがある。登録は「閉じていない・Live・cook した中身が最新(変更の世代が同じ)」のときだけ行い、閉じたとき・Live を
    /// 切ったときは進行中の cook を取り消す(コンパイラのプロセスも止める)。保存済みへの復帰の後に古い一時登録が
    /// 追いかけて届くことはない。
    /// </para>
    /// </summary>
    public sealed class EffectPreviewSession
    {
        private readonly EffectEditorViewModel _vm;
        private readonly RuntimeChannel _channel;
        private readonly SceneSyncService? _sync;
        private readonly EffectPreviewMessages _messages;
        private readonly ILogService? _log;
        private readonly AssetId _assetId;
        private readonly AssetTypeId _typeId;
        private readonly string _liveDirectory;
        private ulong _sessionId;
        private AssetPreviewService? _preview;
        private EffectPreviewRegistry? _states;
        private EffectPreviewState? _state; // Operations(effect.preview-status)が読む状態。VM と同じ値をここにも置く
        private bool _liveDirty;
        private bool _liveRegistered;
        private bool _cooking;
        private bool _closed;
        private int _liveCounter;
        private long _contentGeneration; // 中身が変わるたびに増える(cook した中身が最新か = 登録してよいかの判定)
        private System.Threading.CancellationTokenSource? _cookCancel;

        private EffectPreviewSession(EffectEditorViewModel vm, RuntimeChannel channel, SceneSyncService? sync,
            EffectPreviewMessages messages, ILogService? log, AssetId assetId)
        {
            _vm = vm;
            _channel = channel;
            _sync = sync;
            _messages = messages;
            _log = log;
            _assetId = assetId;
            _typeId = AssetTypeId.Of(typeof(EffectAsset));
            _liveDirectory = Path.Combine(Path.GetTempPath(), "ZenEffectPreview", assetId.ToString());
        }

        private sealed class TabShell : IPreviewWindowShell
        {
            private readonly EditorTab _tab;

            public TabShell(EditorTab tab, ExternalHwndHost host)
            {
                _tab = tab;
                Host = host;
                _tab.Closed += () => Closed?.Invoke();
            }

            public ulong SessionId => 0;
            public ExternalHwndHost? Host { get; }
            public event Action? Closed;
            public void Activate() => _tab.Activate();
            public void Close() => _tab.Close();
        }

        /// <summary>タブにプレビューを結ぶ(埋め込み先が無い・id が無効なら理由をログへ出して何もしない)。</summary>
        public static EffectPreviewSession? Attach(
            EffectEditorViewModel vm, EffectEditorView view, EditorTab tab, AssetId assetId,
            AssetPreviewService preview, RuntimeChannel channel, SceneSyncService? sync, EffectPreviewMessages messages,
            EffectPreviewRegistry states, ILogService? log)
        {
            if (!assetId.IsValid || view.ViewportHost is not { } host)
            {
                log?.Log(LogLevel.Warning,
                    $"Effect エディタのプレビューを開始できません: {(assetId.IsValid ? "ViewportHost が null" : "AssetId が無効")}", "AssetPreview");
                return null;
            }
            var session = new EffectPreviewSession(vm, channel, sync, messages, log, assetId);
            vm.Preview = new EffectPreviewViewModel();
            session._preview = preview;
            // 状態は Open の後にも送る(Open はランタイムの起動・枠の準備を待って遅れて出る。先に送った分はランタイムが
            // 保留するが、窓の再割り当て = Open の再送のたびに今の状態を送り直す)。
            preview.SessionOpenSent += session.OnSessionOpenSent;
            session._sessionId = preview.OpenEmbedded(assetId, session._typeId, new TabShell(tab, host));
            session._states = states;
            session._state = states.Open(assetId);
            session._state.SessionId = session._sessionId;
            session._state.Live = vm.Preview.Live;
            session._state.RequestCapture = session.Capture;
            session._state.Layout = () => (vm.Particles.PartNames.ToList(), vm.Particles.Plans);
            session.Wire(tab);
            return session;
        }

        private void Wire(EditorTab tab)
        {
            EffectPreviewViewModel preview = _vm.Preview!;
            preview.StateChanged += SendState;
            preview.LiveChanged += OnLiveChanged;
            _vm.Visibility.Changed += SendState; // Hide / Solo(保存されない作業状態)
            _messages.StatsReceived += OnStats;
            _messages.SnapshotReceived += OnSnapshot;
            _vm.ContentChanged += OnContentChanged;
            _vm.Analyzed += OnAnalyzed;
            _vm.Saved += OnSaved;
            tab.Closed += Detach;
            // 開いた時点で未保存の編集があれば、保存済みではなく今の中身を映す。
            _liveDirty = _vm.IsDirty;
            SendState();
            if (_liveDirty)
            {
                _ = CookLiveAsync(); // 最初の検査は購読より前に済んでいるので、ここで一度映す
            }
        }

        private void OnLiveChanged(bool live)
        {
            if (_closed)
            {
                return;
            }
            if (_state != null)
            {
                _state.Live = live;
            }
            if (live)
            {
                _liveDirty = true;
                _ = CookLiveAsync();
                return;
            }
            _cookCancel?.Cancel(); // 進行中の cook は登録させない
            if (_liveRegistered)
            {
                RestoreSavedRegistration();
            }
        }

        private void OnSessionOpenSent(ulong sessionId)
        {
            if (sessionId == _sessionId)
            {
                SendState();
            }
        }

        private void Detach()
        {
            _closed = true;
            if (_state != null)
            {
                _states?.Close(_assetId, _state);
            }
            _cookCancel?.Cancel(); // 進行中の cook は完了しても登録しない(下の後始末とも競合させない)
            if (_vm.Preview is { } previewVm)
            {
                previewVm.StateChanged -= SendState;
                previewVm.LiveChanged -= OnLiveChanged;
                _vm.Visibility.Changed -= SendState;
            }
            if (_preview != null)
            {
                _preview.SessionOpenSent -= OnSessionOpenSent;
            }
            _messages.StatsReceived -= OnStats;
            _messages.SnapshotReceived -= OnSnapshot;
            _vm.ContentChanged -= OnContentChanged;
            _vm.Analyzed -= OnAnalyzed;
            _vm.Saved -= OnSaved;
            if (_liveRegistered)
            {
                RestoreSavedRegistration();
            }
            DeleteLiveDirectory();
        }

        private void DeleteLiveDirectory()
        {
            try
            {
                if (Directory.Exists(_liveDirectory))
                {
                    Directory.Delete(_liveDirectory, recursive: true);
                }
            }
            catch (IOException)
            {
                // ランタイムがまだ開いている(次回の起動で上書きされる。一時ディレクトリなので放置してよい)
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        private void SendState()
        {
            if (_vm.Preview is not { } preview)
            {
                return;
            }
            _ = _channel.SendSetEffectPreviewStateAsync(_sessionId, preview.RestartSeq, preview.Loop, preview.Floor, preview.Move,
                preview.Paused, preview.SnapshotSeq, _vm.Visibility.Mask(_vm.PartOwners));
            if (_state != null)
            {
                _state.Paused = preview.Paused;
            }
        }

        /// <summary>Operations から: 止める / 再開する / そのままで粒を読み戻す(VM の操作と同じ経路)。</summary>
        private void Capture(bool? pause)
        {
            if (_vm.Preview is not { } preview)
            {
                return;
            }
            if (pause is bool p && preview.Paused != p)
            {
                preview.Paused = p; // 止めるときはこれ自体が読み戻しを要求する
                if (p)
                {
                    return;
                }
            }
            preview.CaptureCommand.Execute(null);
        }

        private void OnSnapshot(EffectPreviewSnapshotMsgReader msg)
        {
            if (msg.SessionId != _sessionId || _vm.Preview is not { } preview)
            {
                return;
            }
            // 連結配列を Part ごとに切り出す(範囲が壊れていれば空 = 表は「読めない」を出す)。
            var parts = new List<ZenEditor.Effect.Inspect.EffectParticleSnapshotPart>(msg.Parts.Length);
            foreach (EffectPreviewSnapshotPartItem p in msg.Parts)
            {
                bool omitted = p.Omitted != 0;
                uint[] slots = !omitted && (ulong)p.SlotOffset + p.Alive <= (ulong)msg.Slots.Length
                    ? msg.Slots.AsSpan((int)p.SlotOffset, (int)p.Alive).ToArray() : Array.Empty<uint>();
                byte[] particles = Slice(msg.Bytes, p.ParticleOffset, p.ParticleBytes, omitted);
                byte[] display = Slice(msg.Bytes, p.DisplayOffset, p.DisplayBytes, omitted);
                parts.Add(new ZenEditor.Effect.Inspect.EffectParticleSnapshotPart(p.Capacity, p.Alive, slots, particles, display, omitted));
            }
            preview.ApplySnapshot(new ZenEditor.Effect.Inspect.EffectParticleSnapshot(msg.Step, msg.Time, parts));
            if (_state != null)
            {
                _state.SnapshotsReceived++;
                _state.LastSnapshot = _vm.Particles.LastSnapshot;
            }
        }

        private static byte[] Slice(byte[] bytes, uint offset, uint length, bool omitted) =>
            !omitted && (ulong)offset + length <= (ulong)bytes.Length ? bytes.AsSpan((int)offset, (int)length).ToArray() : Array.Empty<byte>();

        private void OnStats(EffectPreviewStatsMsgReader msg)
        {
            if (msg.SessionId != _sessionId || _vm.Preview is not { } preview)
            {
                return;
            }
            var parts = msg.Parts.Select(p => new EffectPartStatsSample(
                p.Capacity, p.Alive, p.SpawnedPerSecond, p.NanCount, p.MaxAlive, p.HasBounds != 0, p.OutOfBounds != 0)).ToList();
            var channels = msg.Channels.Select(c => new EffectChannelStatsSample(c.Written, c.Overflow, c.DroppedByGeneration)).ToList();
            preview.Apply(msg.Time, msg.Restarts, parts, channels);
            if (_state != null)
            {
                _state.StatsReceived++;
                _state.Time = msg.Time;
                _state.Restarts = msg.Restarts;
                _state.Parts = parts;
                _state.Channels = channels;
            }
        }

        private void OnContentChanged()
        {
            _liveDirty = true;
            _contentGeneration++;
        }

        private void OnAnalyzed(EffectCompileResult result)
        {
            if (_vm.Visibility.Hidden.Count > 0 || _vm.Visibility.Solo != null)
            {
                SendState(); // Part の並び(印の番号)が変わったかもしれない
            }
            if (_vm.Preview is { Live: true } && _liveDirty && !result.HasErrors && _vm.Document is { InGesture: false })
            {
                _ = CookLiveAsync();
            }
        }

        private void OnSaved()
        {
            // 保存 → 通常の cook-on-resolve がパスを登録し直す(SceneSync.NotifyAssetSaved)。ライブの一時登録はそれで置き換わる。
            _liveRegistered = false;
            _liveDirty = false;
        }

        /// <summary>登録してよいか(閉じていない・Live・cook した中身が今の中身)。</summary>
        private bool CanRegister(long cookedGeneration) =>
            !_closed && _vm.Preview is { Live: true } && cookedGeneration == _contentGeneration;

        /// <summary>
        /// 今の中身を一時ファイルへ cook してランタイムへ登録し直す(同時に 1 つ。終わったあとに変更があれば続けてもう 1 回)。
        /// UI スレッドで呼ぶ(await の後も UI スレッドに戻る = 下の判定と Detach / Live 切り替えは同じスレッドで順に起きる)。
        /// </summary>
        private async Task CookLiveAsync()
        {
            if (_cooking || _closed || _vm.Document is not { } doc)
            {
                return;
            }
            _cooking = true;
            try
            {
                while (_liveDirty && !_closed && _vm.Preview is { Live: true })
                {
                    _liveDirty = false;
                    long generation = _contentGeneration;
                    var copy = new EffectAsset();
                    EffectSnapshot.Take(doc.Asset).ApplyTo(copy);
                    string name = _vm.AssetTitle;
                    string output = Path.Combine(_liveDirectory, $"live{++_liveCounter}.cooked.znasset");
                    string? failure = null;
                    using var cancel = new System.Threading.CancellationTokenSource();
                    _cookCancel = cancel;
                    EffectCompileResult? result;
                    try
                    {
                        result = await Task.Run(() => EffectCooker.CookToFile(
                            copy, _assetId, _typeId, name, output, doc.Library, out failure, cancel.Token,
                            doc.ReferenceResolver), cancel.Token);
                    }
                    catch (OperationCanceledException)
                    {
                        result = null;
                        failure = null;
                    }
                    finally
                    {
                        _cookCancel = null;
                    }

                    // 待っている間に閉じた / Live を切った / 中身が先へ進んだ → この結果は登録しない。
                    if (!CanRegister(generation))
                    {
                        TryDelete(output);
                        if (_closed)
                        {
                            DeleteLiveDirectory(); // Detach の後で書かれた一時ファイルも残さない
                        }
                        continue; // 中身が進んだだけなら _liveDirty が立っているのでもう一周する
                    }
                    if (result == null)
                    {
                        _log?.Log(LogLevel.Warning, $"Effect のライブプレビューを cook できません: {failure}", "Effect");
                        SetLiveStatus("cook unavailable: " + failure);
                        return;
                    }
                    if (result.HasErrors)
                    {
                        string message = result.Diagnostics.First(d => d.Severity == EffectDiagnosticSeverity.Error).Message;
                        _vm.Preview!.Status = "Not updated: " + message;
                        SetLiveStatus("not updated: " + message);
                        continue;
                    }
                    // 編集で新しく参照した Hard 依存(マテリアル / メッシュ)のパスを先に登録する(保存済みの分は開いたときに
                    // 登録済み。未登録の Hard 依存があるとランタイムは Effect ごと「依存失敗で利用不能」にする)。
                    foreach (AssetId import in EffectCooker.HardImports(result))
                    {
                        _sync?.EnsureAssetPathRegistered(import);
                    }
                    await _channel.SendSceneRegisterAssetPathAsync(_assetId, output);
                    _liveRegistered = true;
                    if (_state != null)
                    {
                        _state.LiveRegistrations++;
                    }
                    SetLiveStatus(null);
                    DeleteOldLiveFiles(output);
                    if (_closed || _vm.Preview is not { Live: true })
                    {
                        // 送信を待つ間に閉じた / Live を切った(復帰はそちらで送った後)→ 今送った一時登録を保存済みへ戻し直す。
                        RestoreSavedRegistration();
                    }
                }
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Warning, $"Effect のライブプレビューに失敗しました: {ex.Message}", "Effect");
            }
            finally
            {
                _cooking = false;
            }
        }

        private void SetLiveStatus(string? status)
        {
            if (_state != null)
            {
                _state.LiveStatus = status;
            }
        }

        private static void TryDelete(string path)
        {
            try
            {
                if (File.Exists(path))
                {
                    File.Delete(path);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        /// <summary>古い一時 cook を消す(直前の 1 つは読み直し中かもしれないので残す)。</summary>
        private void DeleteOldLiveFiles(string current)
        {
            try
            {
                List<string> files = Directory.EnumerateFiles(_liveDirectory, "live*.cooked.znasset")
                    .Where(f => !string.Equals(f, current, StringComparison.OrdinalIgnoreCase))
                    .OrderBy(File.GetLastWriteTimeUtc)
                    .ToList();
                foreach (string file in files.Take(Math.Max(0, files.Count - 1)))
                {
                    File.Delete(file);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        /// <summary>保存済みの cook 結果の登録へ戻す(ライブを止めた・タブを閉じた)。</summary>
        private void RestoreSavedRegistration()
        {
            _liveRegistered = false;
            _sync?.NotifyAssetSaved(_assetId); // 送信済みなら保存済みの cook パスを送り直す(= ランタイムが読み直す)
        }
    }
}
