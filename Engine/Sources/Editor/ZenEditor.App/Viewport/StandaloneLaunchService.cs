using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.App.Config;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Settings;

namespace ZenEditor.App.Viewport
{
    /// <summary>起動したスタンドアロンの身元(runtime.launch が接続待ちに使う)。</summary>
    public sealed record StandaloneLaunchResult(string Slot, int Pid, string LaunchId, string LevelPath);

    /// <summary>
    /// 起動設定「Standalone Game」: 保存済みのアクティブなレベルを、エディタ外の別ウィンドウのランタイムで実行する
    /// (Docs/Design/RuntimeTargets.md §4・§9)。
    ///
    /// 手順は文書化済みのスタンドアロン起動と同じ(Docs/Design/StandaloneLevelLaunch.md):
    /// ① <c>zen cook &lt;level&gt; --runtime --closure</c> でレベルと依存を cooked にする
    /// (エディタ内の cook-on-resolve はレベルを対象外にしている=編集中は SceneSync が流すため)
    /// ② <c>Zen-Entry --project --level --play</c> を起動。<c>--editorlink</c>+<c>--launch</c> を付けるので、
    /// 接続すると枠の名前(Standalone / Standalone-2 …)で一覧に出て、自動で操作対象になる。
    ///
    /// 起動したプロセスはエディタの寿命に縛らない(エディタを閉じてもゲームは残る。Job Object に入れない)。
    /// </summary>
    public sealed class StandaloneLaunchService
    {
        private const string SlotBaseName = "Standalone";

        private readonly RuntimeChannel _channel;
        private readonly ISceneService _scene;
        private readonly IAssetRegistry _registry;
        private readonly IConfigService _config;
        private readonly IToastService _toasts;
        private readonly ILogService _log;
        private bool _busy;

        public StandaloneLaunchService(RuntimeChannel channel, ISceneService scene, IAssetRegistry registry,
            IConfigService config, IToastService toasts, ILogService log)
        {
            _channel = channel;
            _scene = scene;
            _registry = registry;
            _config = config;
            _toasts = toasts;
            _log = log;
        }

        /// <summary>cook / 起動の最中か(二重起動の防止とボタンの見た目用)。</summary>
        public bool IsBusy => _busy;

        /// <summary><see cref="IsBusy"/> が変わった。UI スレッド以外からも届く。</summary>
        public event Action? BusyChanged;

        /// <summary>直近の失敗理由(<see cref="LaunchAsync"/> が null を返したとき。operation がエラー文に使う)。</summary>
        public string? LastError { get; private set; }

        /// <summary>
        /// レベルを cook してスタンドアロンで起動する。<paramref name="levelOverride"/> 省略時はアクティブなレベル。
        /// 失敗はトースト+Output Log(+<see cref="LastError"/>)で null。成功なら身元を返す。
        /// </summary>
        public async Task<StandaloneLaunchResult?> LaunchAsync(AssetId? levelOverride = null)
        {
            if (_busy)
            {
                LastError = "Standalone Game は cook / 起動中です。";
                return null;
            }
            LastError = null;

            AssetId level = levelOverride ?? _scene.ActiveSceneId;
            if (!level.IsValid || !_registry.TryGetAsset(level, out AssetRecord record))
            {
                Fail(levelOverride == null
                    ? "レベルが保存されていません。保存してから Standalone Game を起動してください。"
                    : $"レベルが見つかりません: {level}");
                return null;
            }
            if (_channel.BoundPort == 0)
            {
                Fail("ランタイムとの接続を待ち受けていないため起動できません(Output Log 参照)。");
                return null;
            }
            string? zenExe = ResolveZenCli();
            if (zenExe == null)
            {
                Fail("zen.exe(ZenEditor.CLI)が見つかりません。ZenEditor.CLI をビルドしてください。");
                return null;
            }
            string runtimeExe;
            try
            {
                runtimeExe = RuntimeLocator.ResolveRuntimeExe(_config.Load<RuntimeSettings>());
            }
            catch (Exception ex)
            {
                Fail(ex.Message);
                return null;
            }
            if (levelOverride == null && _scene.ActiveDocument?.IsDirty == true)
            {
                _toasts.Show("未保存の変更は反映されません(保存済みの内容で起動します)。", ToastSeverity.Warning);
            }

            SetBusy(true);
            try
            {
                string levelPath = record.Path; // 仮想パス(拡張子込み)
                _toasts.Show($"Standalone Game: {Path.GetFileNameWithoutExtension(levelPath)} を cook しています…");
                if (!await CookClosureAsync(zenExe, levelPath))
                {
                    Fail("レベルの cook に失敗しました(Output Log 参照)。");
                    return null;
                }

                string slot = NextSlotName();
                string launchId = _channel.RegisterGameLaunch(slot);
                string levelIdentity = levelPath.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                    ? levelPath[..^AssetFile.Extension.Length]
                    : levelPath;
                // パスは引用しない(ランタイムの CommandLine は引用符を剥がさない。空白入りパスは非対応=埋め込みと同じ)。
                string arguments = $"--project={EditorPaths.ProjectDir} --level={levelIdentity} --play " +
                    $"--editorlink={_channel.BoundPort} --launch={launchId} --purpose=game --instance-name={slot}";
                var start = new ProcessStartInfo(runtimeExe, arguments)
                {
                    WorkingDirectory = Path.GetDirectoryName(runtimeExe) ?? string.Empty,
                    UseShellExecute = false,
                };
                using Process? process = Process.Start(start);
                if (process == null)
                {
                    Fail("ランタイムを起動できませんでした。");
                    return null;
                }
                _log.Log(LogLevel.Info, $"Standalone Game を起動しました: {slot} (pid {process.Id}) {arguments}",
                    "LogRuntime", "Editor");
                return new StandaloneLaunchResult(slot, process.Id, launchId, levelPath);
            }
            catch (Exception ex)
            {
                Fail($"Standalone Game を起動できませんでした: {ex.Message}");
                return null;
            }
            finally
            {
                SetBusy(false);
            }
        }

        /// <summary><c>zen cook &lt;level&gt; --project &lt;znproj&gt; --runtime --closure</c>(出力は Output Log へ)。</summary>
        private async Task<bool> CookClosureAsync(string zenExe, string levelPath)
        {
            var start = new ProcessStartInfo(zenExe)
            {
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            start.ArgumentList.Add("cook");
            start.ArgumentList.Add(levelPath);
            start.ArgumentList.Add("--project");
            start.ArgumentList.Add(EditorPaths.ProjectFile);
            start.ArgumentList.Add("--runtime");
            start.ArgumentList.Add("--closure");

            using var process = new Process { StartInfo = start };
            process.OutputDataReceived += (_, e) => LogCookLine(e.Data, LogLevel.Info);
            process.ErrorDataReceived += (_, e) => LogCookLine(e.Data, LogLevel.Warning);
            if (!process.Start())
            {
                return false;
            }
            process.BeginOutputReadLine();
            process.BeginErrorReadLine();
            await process.WaitForExitAsync();
            return process.ExitCode == 0;
        }

        private void LogCookLine(string? line, LogLevel level)
        {
            if (!string.IsNullOrWhiteSpace(line))
            {
                _log.Log(level, line, "LogCook", "Standalone");
            }
        }

        /// <summary>
        /// 枠の名前。既に接続中の枠と重ならない最小のもの(Standalone, Standalone-2, …)。
        /// 落ちた枠の名前は再利用する(=再起動しても同じ名前で出る)。空白は使わない(引数を引用できないため)。
        /// </summary>
        private string NextSlotName()
        {
            var inUse = _channel.Targets
                .Where(t => t.IsConnected && t.LaunchSlot != null)
                .Select(t => t.LaunchSlot!)
                .ToHashSet(StringComparer.Ordinal);
            if (!inUse.Contains(SlotBaseName))
            {
                return SlotBaseName;
            }
            for (int n = 2; ; n++)
            {
                string name = $"{SlotBaseName}-{n}";
                if (!inUse.Contains(name))
                {
                    return name;
                }
            }
        }

        /// <summary>
        /// zen.exe の場所: 環境変数 ZEN_CLI_EXE → dev レイアウト
        /// (<c>&lt;Editor&gt;/ZenEditor.App/bin/&lt;Config&gt;/&lt;tfm&gt;</c> → <c>&lt;Editor&gt;/ZenEditor.CLI/bin/&lt;Config&gt;/&lt;tfm&gt;/zen.exe</c>)。
        /// </summary>
        private static string? ResolveZenCli()
        {
            string? env = Environment.GetEnvironmentVariable("ZEN_CLI_EXE");
            if (!string.IsNullOrEmpty(env))
            {
                return File.Exists(env) ? env : null;
            }
            string baseDir = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string tfm = Path.GetFileName(baseDir);
            string config = Path.GetFileName(Path.GetDirectoryName(baseDir) ?? string.Empty);
            string? appProject = Path.GetDirectoryName(Path.GetDirectoryName(Path.GetDirectoryName(baseDir))); // …/ZenEditor.App
            string? editorRoot = appProject == null ? null : Path.GetDirectoryName(appProject);                // …/Editor
            if (editorRoot == null)
            {
                return null;
            }
            string candidate = Path.Combine(editorRoot, "ZenEditor.CLI", "bin", config, tfm, "zen.exe");
            return File.Exists(candidate) ? candidate : null;
        }

        private void Fail(string message)
        {
            LastError = message;
            _log.Log(LogLevel.Error, message, "LogRuntime", "Editor");
            _toasts.Show(message, ToastSeverity.Error);
        }

        private void SetBusy(bool busy)
        {
            if (_busy == busy)
            {
                return;
            }
            _busy = busy;
            BusyChanged?.Invoke();
        }
    }
}
