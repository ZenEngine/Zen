using System;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// 実行モード(Play)/編集モード(Stop)をエディタ側で司る。入口はシェルフの ▶/■(MainWindowViewModel)。
    /// 二世界 PIE(GameWorld/EditorWorld): Play で EditorWorld を複製した GameWorld を実行し、Stop で破棄する。
    /// **editor world は play 中に触られない**(実行は複製上)ため、Stop での巻き戻し(スナップショット再送)は不要。
    ///  - Play: ランタイム未起動なら起動し、接続確立時に `play` を送る。起動済みなら即送る(console `play`
    ///          → ランタイムの PlaySessionSubsystem → EngineLoop::EnterPlay)。
    ///  - Stop: `stop`(→ ExitPlay=GameWorld 破棄・編集世界へ戻る)。
    ///  - 接続時(Play 起因でない): `script.stop` を送って編集モードから始める(standalone は既定 play のため
    ///          editor world のスクリプトを凍結する。世界切替ではなく素の play-mode 落とし)。
    /// edit 中もスクリプトのアタッチ/プロパティ適用は生きる(Inspector は動く)。止まるのは OnUpdate 系のみ。
    ///
    /// Play/Stop は編集ビューポート(PIE)専用。Pause/Step は**操作対象**(シェルフで選んだランタイム。
    /// 既定は編集ビューポート)へ送り、ボタンの状態も操作対象の PlayStateMsg を写す(Docs/Design/RuntimeTargets.md §8)。
    /// </summary>
    public sealed class PlayModeService
    {
        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly IToastService _toasts;

        /// <summary>Play 起因でランタイムを起動した印。接続確立時に一度だけ消費する。</summary>
        private bool _playOnConnect;

        /// <summary>ターゲットごとの最新の PlayStateMsg(変化時だけ届くので最後の値を覚える)。</summary>
        private readonly ConditionalWeakTable<RuntimeTarget, PlayStateInfo> _targetPlayStates = new();

        private sealed record PlayStateInfo(bool Playing, bool PauseRequested, bool PauseEffective);

        /// <summary>エディタが把握しているプレイ状態(ランタイム側の真実の写し)。</summary>
        public bool IsPlaying { get; private set; }

        /// <summary>
        /// 操作対象でデバッグ用 Pause の要求があるか(ランタイムの PlayStateMsg の写し。Docs/Design/PlayPause.md §10)。
        /// <see cref="IsPauseEffective"/> が false のときは予約(準備完了で止まる)。
        /// </summary>
        public bool IsPauseRequested => IsOperatingEditorViewport ? _editorPauseRequested : OtherTargetState?.PauseRequested ?? false;

        /// <summary>操作対象が実際に止まっているか(予約ではない)。</summary>
        public bool IsPauseEffective => IsOperatingEditorViewport ? _editorPauseEffective : OtherTargetState?.PauseEffective ?? false;

        /// <summary>Pause/Step を送れるか(操作対象が実行中)。</summary>
        public bool CanPauseOrStep => IsOperatingEditorViewport
            ? IsPlaying
            : _channel.ActiveTarget is { IsConnected: true } && (OtherTargetState?.Playing ?? false);

        private bool _editorPauseRequested;
        private bool _editorPauseEffective;

        /// <summary>操作対象が編集ビューポート(既定)か。</summary>
        private bool IsOperatingEditorViewport => _channel.ActiveTarget == null;

        private PlayStateInfo? OtherTargetState =>
            _channel.ActiveTarget is { } target && _targetPlayStates.TryGetValue(target, out PlayStateInfo? state) ? state : null;

        /// <summary><see cref="IsPlaying"/> / Pause の状態が変化したとき。非 UI スレッドから届き得る。</summary>
        public event Action? Changed;

        public PlayModeService(
            RuntimeChannel channel,
            ViewportService viewport,
            IToastService toasts)
        {
            _channel = channel;
            _viewport = viewport;
            _toasts = toasts;
            _channel.RuntimeConnected += OnRuntimeConnected;
            _channel.OnTarget<ZenEditor.Generated.Cpp.PlayStateMsgReader>(OnPlayState);
            // 操作対象の切り替え/切断でボタンの状態(Pause/Step の可否・押下)が変わる。
            _channel.ActiveTargetChanged += () => Changed?.Invoke();
            _channel.TargetsChanged += () => Changed?.Invoke();
            _viewport.StateChanged += () =>
            {
                if (!_viewport.IsRunning && (IsPlaying || _editorPauseRequested))
                {
                    IsPlaying = false;
                    _editorPauseRequested = false;
                    _editorPauseEffective = false;
                    Changed?.Invoke();
                }
            };
        }

        /// <summary>
        /// ランタイムからの Play / Pause 状態の通知(変化したときだけ届く。どのターゲットからも受ける)。
        /// 編集ビューポートの分は <see cref="IsPlaying"/> にも写す: Play の真実はランタイムの PlaySession で、ランタイム側だけで
        /// 終わる停止(ゲームビューポートの Escape、console の `stop`、起動引数 `--play` からの開始)はこの通知でしか分からない。
        /// 2026-10-27 まで Pause しか写していなかったので、Escape で抜けた後も ▶/■ が実行中のままだった。
        /// </summary>
        private void OnPlayState(RuntimeTarget target, ZenEditor.Generated.Cpp.PlayStateMsgReader state)
        {
            bool playing = state.Playing != 0;
            bool requested = playing && state.PauseRequested != 0;
            bool effective = playing && state.PauseEffective != 0;
            _targetPlayStates.AddOrUpdate(target, new PlayStateInfo(playing, requested, effective));
            if (target.IsEditorViewport)
            {
                bool changed = false;
                if (IsPlaying != playing)
                {
                    IsPlaying = playing;
                    changed = true;
                }
                if (requested != _editorPauseRequested || effective != _editorPauseEffective)
                {
                    _editorPauseRequested = requested;
                    _editorPauseEffective = effective;
                    changed = true;
                }
                if (!changed)
                {
                    return;
                }
            }
            Changed?.Invoke();
        }

        /// <summary>操作対象の一時停止 / 解除を切り替える(実行中だけ。ランタイムの play.togglepause)。</summary>
        public Task TogglePauseAsync() => CanPauseOrStep ? SendConsoleAsync("play.togglepause") : Task.CompletedTask;

        /// <summary>操作対象を 1 フレーム進める(Pause していなければ Pause してから。ランタイムの play.step)。</summary>
        public Task StepAsync() => CanPauseOrStep ? SendConsoleAsync("play.step") : Task.CompletedTask;

        private async Task SendConsoleAsync(string command)
        {
            try
            {
                await _channel.SendConsoleCommandAsync(_channel.ActiveTarget, command);
            }
            catch (Exception ex)
            {
                _toasts.Show(new Toast
                {
                    Message = $"ランタイムへ送信できませんでした(未接続?): {ex.Message}",
                    Severity = ToastSeverity.Error,
                });
            }
        }

        private void OnRuntimeConnected()
        {
            bool play = _playOnConnect;
            _playOnConnect = false;
            if (play)
            {
                _ = SendPlayAsync(play: true, quiet: false); // Play 起因の起動 → 接続確立で実行モードへ
            }
            else
            {
                // 接続時は編集モードから始める(standalone ランタイムは既定 play=editor world のスクリプトが
                // 走っているため凍結する)。毎回の定常動作なのでトーストしない。
                _ = SendConsoleQuietAsync("script.stop");
            }
        }

        public async Task PlayAsync()
        {
            if (!_viewport.IsRunning)
            {
                _playOnConnect = true;
                _viewport.Start(); // 接続確立時(RuntimeConnected)に `play` が送られる
                return;
            }
            await SendPlayAsync(play: true, quiet: false);
        }

        public async Task StopAsync()
        {
            _playOnConnect = false;
            if (!_viewport.IsRunning)
            {
                return;
            }
            await SendPlayAsync(play: false, quiet: false);
        }

        private async Task SendPlayAsync(bool play, bool quiet)
        {
            try
            {
                // 二世界 PIE: `play`/`stop` は PlaySessionSubsystem が受け、EngineLoop が GameWorld を
                // 生成/複製/破棄する(スクリプトも editor→game のクローンへ移送=interop v7)。editor world は
                // play 中不変なので、Stop 後の巻き戻し(スナップショット再送)は不要。
                await _channel.SendConsoleCommandAsync(play ? "play" : "stop");
                if (IsPlaying != play)
                {
                    IsPlaying = play;
                    if (!play)
                    {
                        // 停止で Pause も消える(ランタイムの通知より先にボタンを戻す)。
                        _editorPauseRequested = false;
                        _editorPauseEffective = false;
                    }
                    Changed?.Invoke();
                }
                // 成功トーストは出さない(モードはシェルフの ▶/■ の見た目で分かる。失敗だけ通知)。
            }
            catch (Exception ex)
            {
                if (!quiet)
                {
                    _toasts.Show(new Toast
                    {
                        Message = $"ランタイムへ送信できませんでした(未接続?): {ex.Message}",
                        Severity = ToastSeverity.Error,
                    });
                }
            }
        }

        private async Task SendConsoleQuietAsync(string command)
        {
            try
            {
                await _channel.SendConsoleCommandAsync(command);
            }
            catch
            {
                // 接続直後の定常操作(edit 落とし)。失敗はトーストせず握り潰す(次の操作で回復する)。
            }
        }
    }
}
