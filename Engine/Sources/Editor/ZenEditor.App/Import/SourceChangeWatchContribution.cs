using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.App.Import
{
    /// <summary>
    /// インポート元(FBX/PNG 等)の外部更新(VCS update / エクスプローラでの上書き)を検知して再インポートを提案する。
    /// 見張る対象と基準は <see cref="ImportSourceTracker"/>(台帳 ∪ 封筒の取り込み記録。別マシンで取り込んだアセットも対象)。
    /// 契機は 3 つ: (1) メイン窓のアクティブ化(エディタ外で作業して戻ってきた瞬間)、
    /// (2) ソースのディレクトリを <see cref="FileSystemWatcher"/> で監視(エディタ前面のまま更新された場合)、
    /// (3) コンテンツ索引の初回スキャン完了(起動時。閉じている間の更新を拾う)。
    /// どれもデバウンスして 1 回の判定にまとめ、判定(size/mtime → ハッシュ確定)は背景スレッドで行う。
    /// 「Later」は同じ内容(ハッシュ)のあいだ再提案しない。
    /// エディタ本体の contribution なので CLI 構成には存在しない(無対話経路を邪魔しない)。
    /// </summary>
    internal sealed class SourceChangeWatchContribution : IModuleContribution, IDisposable
    {
        private readonly IImportLedger _ledger;
        private readonly IAssetImportService _import;
        private readonly IImportOptionsPrompt _prompt;
        private readonly IContentMount _mount;
        private readonly IContentStore _store;
        private readonly ILogService _log;
        private readonly IProgressService _progress;
        private readonly IToastService? _toast;
        private readonly ImportSourceTracker _tracker;

        private readonly List<FileSystemWatcher> _watchers = new();
        private readonly Dictionary<string, string> _snoozedHashBySource = new(StringComparer.OrdinalIgnoreCase);
        private DispatcherTimer? _debounce;
        private DispatcherTimer? _rebuildDebounce;
        private bool _checking;
        private bool _hooked;

        public SourceChangeWatchContribution(
            IImportLedger ledger, IAssetImportService import, IImportOptionsPrompt prompt,
            IContentMount mount, IContentStore store, IAssetRegistry registry, ISourceRootRegistry roots,
            ILogService log, IProgressService progress, IToastService? toast = null)
        {
            _ledger = ledger;
            _import = import;
            _prompt = prompt;
            _mount = mount;
            _store = store;
            _log = log;
            _progress = progress;
            _toast = toast;
            _tracker = new ImportSourceTracker(ledger, registry, mount, roots, import.IsSceneSource);
        }

        public void Contribute()
        {
            // 貢献はメイン窓の生成前に走るので、窓が出てから配線する(ApplicationIdle で再試行)。
            Dispatcher.UIThread.Post(TryHookMainWindow, DispatcherPriority.ApplicationIdle);
            _ledger.Changed += () => Dispatcher.UIThread.Post(ScheduleRebuildWatchers);
            // 索引の変化(初回スキャン完了=null / 取り込みで増えた等)。監視対象が増えるので張り直し、
            // 起動時(初回スキャン)はそのまま判定へ(エディタを閉じている間の更新を拾う)。
            _store.OnFileLoaded += folder =>
            {
                ScheduleRebuildWatchers();
                if (folder == null)
                {
                    Schedule();
                }
            };
        }

        private void TryHookMainWindow()
        {
            if (_hooked)
            {
                return;
            }
            if ((Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow is not { } window)
            {
                Dispatcher.UIThread.Post(TryHookMainWindow, DispatcherPriority.ApplicationIdle);
                return;
            }
            _hooked = true;
            window.Activated += (_, _) => Schedule();
            RebuildWatchers();
            Schedule(); // 起動直後: エディタを閉じている間の更新を拾う(索引が未完なら台帳分だけ・完了時に再判定)
        }

        // ===== 監視(ソースが置かれたディレクトリ単位) =====

        private void ScheduleRebuildWatchers()
        {
            // 索引の増分・台帳の連続記録で張り直しが連打されないよう畳む。
            _rebuildDebounce ??= new DispatcherTimer(TimeSpan.FromSeconds(1), DispatcherPriority.Background, (_, _) =>
            {
                _rebuildDebounce!.Stop();
                RebuildWatchers();
            });
            _rebuildDebounce.Stop();
            _rebuildDebounce.Start();
        }

        private void RebuildWatchers()
        {
            var dirs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string source in _tracker.KnownSources())
            {
                string? dir = Path.GetDirectoryName(source);
                if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir))
                {
                    dirs.Add(PathHelperDir(dir));
                }
            }
            if (dirs.SetEquals(_watchers.Select(w => PathHelperDir(w.Path))))
            {
                return; // 監視集合が同じなら張り直さない(イベント取りこぼしの窓を作らない)
            }
            foreach (FileSystemWatcher w in _watchers)
            {
                w.Dispose();
            }
            _watchers.Clear();
            foreach (string dir in dirs)
            {
                try
                {
                    var w = new FileSystemWatcher(dir)
                    {
                        IncludeSubdirectories = false,
                        NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.Size | NotifyFilters.FileName,
                    };
                    FileSystemEventHandler onChange = (_, e) => OnFsChange(e.FullPath);
                    w.Changed += onChange;
                    w.Created += onChange;
                    w.Renamed += (_, e) => OnFsChange(e.FullPath);
                    w.EnableRaisingEvents = true;
                    _watchers.Add(w);
                }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
                {
                    // 監視できないディレクトリ(ネットワーク断等)はアクティブ化契機だけに頼る。
                }
            }
        }

        private static string PathHelperDir(string dir) => Core.PathHelper.Normalize(dir).TrimEnd('/');

        private void OnFsChange(string fullPath)
        {
            // 見張っているソースの変更だけ拾う(同じディレクトリの無関係なファイルで判定を走らせない)。
            if (_tracker.IsKnownSource(fullPath))
            {
                Dispatcher.UIThread.Post(Schedule);
            }
        }

        private void Schedule()
        {
            // 連続イベント(VCS の展開・アクティブ化の連打)を 1.5 秒に畳む。
            _debounce ??= new DispatcherTimer(TimeSpan.FromSeconds(1.5), DispatcherPriority.Background, (_, _) =>
            {
                _debounce!.Stop();
                _ = CheckAsync();
            });
            _debounce.Stop();
            _debounce.Start();
        }

        // ===== 判定 → 提案 → 再インポート =====

        private async Task CheckAsync()
        {
            if (_checking)
            {
                return; // ダイアログ表示中/再インポート中の再入は無視(完了後の次の契機で拾う)
            }
            _checking = true;
            try
            {
                // 基準の確定(封筒ヘッダ読み)とハッシュ確定は I/O(大きな FBX)なので背景で。
                IReadOnlyList<ImportLedgerEntry> outOfDate = await Task.Run(() =>
                    _tracker.Gather().Where(e => e.IsOutOfDate())
                        .OrderBy(e => e.Source, StringComparer.OrdinalIgnoreCase).ToList());
                var candidates = new List<ImportLedgerEntry>();
                var currentHashes = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (ImportLedgerEntry entry in outOfDate)
                {
                    string hash;
                    try { hash = await Task.Run(() => AssetHash.OfFileHex(entry.Source)); }
                    catch (IOException) { continue; }
                    currentHashes[entry.Source] = hash;
                    if (_snoozedHashBySource.TryGetValue(entry.Source, out string? snoozed)
                        && string.Equals(snoozed, hash, StringComparison.OrdinalIgnoreCase))
                    {
                        continue; // 「Later」済みで内容が変わっていない
                    }
                    candidates.Add(entry);
                }
                if (candidates.Count == 0)
                {
                    return;
                }

                ReimportPromptResult result = await _prompt.PromptReimportAsync(candidates);
                switch (result.Choice)
                {
                    case ReimportPromptChoice.Reimport:
                        await ReimportAsync(result.Selected);
                        // 未選択分は「Later」扱い(次に内容が変わるまで尋ねない)。
                        foreach (ImportLedgerEntry entry in candidates.Except(result.Selected))
                        {
                            _snoozedHashBySource[entry.Source] = currentHashes[entry.Source];
                        }
                        break;
                    case ReimportPromptChoice.Ignore:
                        foreach (ImportLedgerEntry entry in candidates)
                        {
                            if (entry.TryStamp())
                            {
                                // 今の内容を基準にする=次に変わるまで沈黙。ローカル台帳にだけ記録し、封筒(VCS 管理)は触らない。
                                entry.ImportedAtUtc = DateTime.UtcNow;
                                _ledger.Record(entry);
                            }
                        }
                        break;
                    default:
                        foreach (ImportLedgerEntry entry in candidates)
                        {
                            _snoozedHashBySource[entry.Source] = currentHashes[entry.Source];
                        }
                        break;
                }
            }
            catch (Exception ex)
            {
                _log.Log(LogLevel.Error, $"Source change check failed: {ex.Message}", category: "LogImport");
            }
            finally
            {
                _checking = false;
            }
        }

        private async Task ReimportAsync(IReadOnlyList<ImportLedgerEntry> entries)
        {
            int ok = 0, failed = 0;
            foreach (ImportLedgerEntry entry in entries)
            {
                string name = Path.GetFileName(entry.Source);
                using IProgressHandle op = _progress.Begin($"Reimport {name}");
                op.Report($"再インポート中… ({name})");
                bool success;
                try
                {
                    success = await ReimportOneAsync(entry);
                }
                catch (Exception ex)
                {
                    _log.Log(LogLevel.Error, $"Reimport failed: {entry.Source}: {ex.Message}", category: "LogImport");
                    success = false;
                }
                if (success)
                {
                    ok++;
                    _log.Log(LogLevel.Info, $"Reimported (source changed): {entry.Source} -> {entry.TargetFolder}", category: "LogImport");
                }
                else
                {
                    failed++;
                    _log.Log(LogLevel.Error, $"Reimport failed (source changed): {entry.Source}", category: "LogImport");
                }
            }
            if (_toast != null && (ok > 0 || failed > 0))
            {
                _toast.Show(
                    failed == 0 ? $"再インポート完了: {ok} 件" : $"再インポート: {ok} 件成功, {failed} 件失敗(Output Log 参照)",
                    failed == 0 ? ToastSeverity.Info : ToastSeverity.Warning);
            }
        }

        /// <summary>
        /// シーン(外部ツール=1 ソース→多アセット)は取り込み先フォルダを同一 AssetId のまま焼き直す。
        /// 単体アセット(in-process)は生成物の .znasset をその場で焼き直す。設定は台帳の記録をサービスが引く。
        /// </summary>
        private async Task<bool> ReimportOneAsync(ImportLedgerEntry entry)
        {
            if (entry.IsScene)
            {
                SceneReimportResult? result = await _import.ReimportSceneInPlaceAsync(entry.TargetFolder, entry.Source);
                if (result == null)
                {
                    return false;
                }
                foreach (string unmatched in result.Unmatched)
                {
                    _log.Log(LogLevel.Warning, $"Reimport: unmatched (kept as is): {unmatched}", category: "LogImport");
                }
                return true;
            }
            if (string.IsNullOrEmpty(entry.PrimaryAsset)
                || !_mount.TryResolve(entry.PrimaryAsset, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                _log.Log(LogLevel.Warning,
                    $"Reimport: produced asset not found for {entry.Source} ({entry.PrimaryAsset}). Removing ledger entry.",
                    category: "LogImport");
                _ledger.Remove(entry.Source); // 生成物が消えている = 追跡対象外
                return false;
            }
            return _import.ReimportInPlace(real);
        }

        public void Dispose()
        {
            foreach (FileSystemWatcher w in _watchers)
            {
                w.Dispose();
            }
            _watchers.Clear();
            _debounce?.Stop();
            _rebuildDebounce?.Stop();
        }
    }
}
