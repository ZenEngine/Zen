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
    /// インポート元(FBX/PNG 等)の外部更新を検知して再インポートを提案する。
    /// 根拠は <see cref="IImportLedger"/>(ソース → 取り込み先・設定・内容スタンプ)。
    /// 契機は 2 つ: (1) メイン窓のアクティブ化(SVN update など、エディタ外で作業して戻ってきた瞬間)、
    /// (2) 台帳に載っているソースのディレクトリを <see cref="FileSystemWatcher"/> で監視(エディタ前面のまま更新された場合)。
    /// どちらもデバウンスして 1 回の判定にまとめ、判定(size/mtime → ハッシュ確定)は背景スレッドで行う。
    /// 「Later」は同じ内容(ハッシュ)のあいだ再提案しない。
    /// エディタ本体の contribution なので CLI 構成には存在しない(無対話経路を邪魔しない)。
    /// </summary>
    internal sealed class SourceChangeWatchContribution : IModuleContribution, IDisposable
    {
        private readonly IImportLedger _ledger;
        private readonly IAssetImportService _import;
        private readonly IImportOptionsPrompt _prompt;
        private readonly IContentMount _mount;
        private readonly ILogService _log;
        private readonly IProgressService _progress;
        private readonly IToastService? _toast;

        private readonly List<FileSystemWatcher> _watchers = new();
        private readonly Dictionary<string, string> _snoozedHashBySource = new(StringComparer.OrdinalIgnoreCase);
        private DispatcherTimer? _debounce;
        private bool _checking;
        private bool _hooked;

        public SourceChangeWatchContribution(
            IImportLedger ledger, IAssetImportService import, IImportOptionsPrompt prompt,
            IContentMount mount, ILogService log, IProgressService progress, IToastService? toast = null)
        {
            _ledger = ledger;
            _import = import;
            _prompt = prompt;
            _mount = mount;
            _log = log;
            _progress = progress;
            _toast = toast;
        }

        public void Contribute()
        {
            // 貢献はメイン窓の生成前に走るので、窓が出てから配線する(ApplicationIdle で再試行)。
            Dispatcher.UIThread.Post(TryHookMainWindow, DispatcherPriority.ApplicationIdle);
            _ledger.Changed += () => Dispatcher.UIThread.Post(RebuildWatchers);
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
            Schedule(); // 起動直後: エディタを閉じている間の更新を拾う
        }

        // ===== 監視(台帳のソースが置かれたディレクトリ単位) =====

        private void RebuildWatchers()
        {
            foreach (FileSystemWatcher w in _watchers)
            {
                w.Dispose();
            }
            _watchers.Clear();
            var dirs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (ImportLedgerEntry entry in _ledger.Entries)
            {
                string? dir = Path.GetDirectoryName(entry.Source);
                if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir))
                {
                    dirs.Add(dir);
                }
            }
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

        private void OnFsChange(string fullPath)
        {
            // 台帳に載っているソースの変更だけ拾う(同じディレクトリの無関係なファイルで判定を走らせない)。
            if (_ledger.TryGet(fullPath, out _))
            {
                Dispatcher.UIThread.Post(Schedule);
            }
        }

        private void Schedule()
        {
            // 連続イベント(SVN の展開・アクティブ化の連打)を 1.5 秒に畳む。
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
                // ハッシュ確定は I/O(大きな FBX)なので背景で。
                IReadOnlyList<ImportLedgerEntry> outOfDate = await Task.Run(_ledger.FindOutOfDate);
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
                                _ledger.Record(entry); // 今の内容を基準にする=次に変わるまで沈黙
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
        }
    }
}
