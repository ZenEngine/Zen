using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Threading;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.Services;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# ゲームスクリプトのエディタ統合(Tools メニュー)。
    ///  - New C# Script…: 名前入力 → Scripts/&lt;Name&gt;.cs をテンプレート生成(csproj/sln は初回自動生成)→ dotnet build
    ///  - Build C# Scripts: dotnet build(実行中のランタイムは Game.dll を watch していて自動ホットリロード)
    ///  - ビルドは**明示操作のみ**(このメニュー or 外部 IDE のビルド)。保存 watch の自動ビルドは廃止 —
    ///    IDE のビルドと同じ csproj へ同時に走って obj/ を取り合う(IDE 側が sharing violation で失敗する)ため。
    ///    リロードのトリガは Game.dll の変化なので、誰がビルドしても反映される。
    ///  - Open C# Scripts in IDE: sln をソリューションコンテキストで開く(VS で編集・ビルド・アタッチデバッグ)
    ///  - .cs ダブルクリック: <see cref="CSharpScriptEditorProvider"/>(拡張子振り分け)が同じ経路で IDE を開く
    /// さらに scripts.schema.json(ランタイムの ZenManaged が(再)ロードごとに出力)を watch し、
    /// <see cref="TypeRegistry.ApplyOverlay"/> で**ライブ反映**する — 新しいスクリプト型がエディタ再起動なしで
    /// Add Component 一覧と詳細パネルに出る。
    /// </summary>
    internal sealed class ScriptingContribution : IModuleContribution
    {
        private const string NewScriptCommandId = "Scripts.NewScript";
        private const string NewScriptHereCommandId = "Scripts.NewScriptHere"; // コンテンツブラウザ右クリック版
        private const string BuildCommandId = "Scripts.Build";
        private const string OpenIdeCommandId = "Scripts.OpenIde";
        private const string AttachDebuggerCommandId = "Scripts.AttachDebugger";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IToastService _toasts;
        private readonly TypeRegistry _registry;
        private readonly ContentBrowserPaneRegistry _browsers; // 現在フォルダの取得元(アクティブなペイン)
        private readonly IContentMount _mount;
        private readonly IAssetEditorService _editors; // .cs のダブルクリックを拡張子振り分けで受ける
        private readonly IRuntimeProcessProvider _runtimeProcess; // デバッガアタッチ先(埋め込みランタイム)の PID 取得用
        private FileSystemWatcher? _schemaWatcher;
        private string _lastAppliedSchema = string.Empty; // 同一内容の再出力(ランタイム再起動ごと)でトーストを繰り返さない

        public ScriptingContribution(
            ICommandRegistry commands,
            IMenuService menus,
            IToastService toasts,
            TypeRegistry registry,
            ContentBrowserPaneRegistry browsers,
            IContentMount mount,
            IAssetEditorService editors,
            IRuntimeProcessProvider runtimeProcess)
        {
            _commands = commands;
            _menus = menus;
            _toasts = toasts;
            _registry = registry;
            _browsers = browsers;
            _mount = mount;
            _editors = editors;
            _runtimeProcess = runtimeProcess;
        }

        public void Contribute()
        {
            // /Scripts マウントの実ディレクトリを掘る(貢献=初回スキャンより前に走るため、ContentDatabase の
            // scan/watch が最初からこのルートを拾える)。
            if (EditorPaths.HasProject)
            {
                Directory.CreateDirectory(EditorPaths.ProjectScriptsDir);
            }

            // .cs はアセット型(ヘッダ)を持たないので拡張子キーで参加する。開く=外部 IDE(sln コンテキスト)。
            _editors.RegisterProvider(new CSharpScriptEditorProvider(_mount, _toasts));

            _commands.Register(new CommandDescriptor
            {
                Id = NewScriptCommandId,
                Title = "New C# Script…",
                Category = "Scripts",
                Execute = ctx => { _ = NewScriptAsync(EditorPaths.ProjectScriptsDir); },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = BuildCommandId,
                ExternallyInvocable = true, // context-free: zen command invoke Scripts.Build
                Title = "Build C# Scripts",
                Category = "Scripts",
                Execute = ctx => { _ = BuildAsync(showSuccessToast: true); },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = OpenIdeCommandId,
                Title = "Open C# Scripts in IDE",
                Category = "Scripts",
                Execute = ctx => OpenInIde(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = AttachDebuggerCommandId,
                Title = "Attach C# Debugger (VS)",
                Category = "Scripts",
                Execute = ctx => AttachVsDebugger(),
            });

            _menus.Menu(MenuIds.MainMenu).Section("Tools")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section("Scripts")
                .Add(NewScriptCommandId);
            _menus.Menu("MainMenu/Tools").Section("Scripts").Add(BuildCommandId);
            _menus.Menu("MainMenu/Tools").Section("Scripts").Add(OpenIdeCommandId);
            _menus.Menu("MainMenu/Tools").Section("Scripts").Add(AttachDebuggerCommandId);

            // play/stop はメニューではなくシェルフの ▶/■(PlayModeService 経由)が唯一の入口。

            // コンテンツブラウザの右クリック(グリッド)からも作成できるようにする。現在フォルダが
            // /Scripts 配下ならそこへ、それ以外(/Game 等)は Scripts ルートへ作る。
            _commands.Register(new CommandDescriptor
            {
                Id = NewScriptHereCommandId,
                Title = "New C# Script…",
                Category = "Scripts",
                CanExecute = ctx => ctx.InGrid(),
                Execute = ctx => { _ = NewScriptAsync(ResolveBrowserTargetDirectory()); },
            });
            _menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Create")
                .Add(NewScriptHereCommandId, isVisible: c => c.InGrid());

            StartSchemaWatcher();
        }

        /// <summary>コンテンツブラウザの現在フォルダを .cs の作成先(実パス)へ解決する。/Scripts 外は Scripts ルート。</summary>
        private string ResolveBrowserTargetDirectory()
        {
            string current = _browsers.Active?.CurrentFolder ?? "/";
            if (current.StartsWith(EditorPaths.ScriptsVirtualRoot, StringComparison.Ordinal)
                && _mount.TryResolve(current, out string real) && Directory.Exists(real))
            {
                return real;
            }
            return EditorPaths.ProjectScriptsDir;
        }

        // ===== New C# Script =====

        private async Task NewScriptAsync(string targetDirectory)
        {
            if (!EditorPaths.HasProject)
            {
                ShowError("プロジェクトが開かれていません。");
                return;
            }
            Window? owner = (Avalonia.Application.Current?.ApplicationLifetime
                as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            if (owner == null)
            {
                return;
            }
            string? name = await ScriptNameDialog.ShowAsync(owner);
            if (string.IsNullOrEmpty(name))
            {
                return;
            }
            if (!Regex.IsMatch(name, "^[A-Za-z_][A-Za-z0-9_]*$"))
            {
                ShowError($"クラス名として使えません: {name}");
                return;
            }

            try
            {
                Directory.CreateDirectory(targetDirectory);
                string csFile = Path.Combine(targetDirectory, name + ".cs");
                if (File.Exists(csFile))
                {
                    ShowError($"既に存在します: {csFile}");
                    return;
                }
                ScriptWorkspace.EnsureWorkspace(); // csproj/sln は Scripts ルート(配下の .cs は SDK 既定 glob で拾われる)
                File.WriteAllText(csFile, ScriptTemplate(name), new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));

                _toasts.Show(new Toast
                {
                    Message = $"{name}.cs を作成しました。ビルド中…",
                    Severity = ToastSeverity.Info,
                    LinkText = "ファイルを開く",
                    OnLinkClick = () => OpenWithShell(csFile),
                });
                // ビルド成功でランタイムが自動リロードし、schema 再出力 → watcher がレジストリへライブ反映する。
                await BuildAsync(showSuccessToast: true);
            }
            catch (Exception ex)
            {
                ShowError($"スクリプト作成に失敗しました: {ex.Message}");
            }
        }

        private static string ScriptTemplate(string name) =>
            $$"""
            using System.Numerics;
            using ZenManaged;

            namespace Game;

            [Component, AddComponentMenu("Scripts/{{name}}")]
            public sealed partial class {{name}} : Component
            {
                public override void OnAddedToWorld()
                {
                }

                [Update]
                private void Update(in TickContext context)
                {
                }
            }
            """;

        // ===== Build =====

        private async Task BuildAsync(bool showSuccessToast)
        {
            string? csproj = ScriptWorkspace.FindCsproj();
            if (csproj == null)
            {
                ShowError("Scripts/ に csproj がありません(New C# Script… で作成されます)。");
                return;
            }
            try
            {
                var psi = new ProcessStartInfo("dotnet")
                {
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    WorkingDirectory = Path.GetDirectoryName(csproj)!,
                };
                psi.ArgumentList.Add("build");
                psi.ArgumentList.Add(csproj);
                psi.ArgumentList.Add("-v");
                psi.ArgumentList.Add("q");
                psi.ArgumentList.Add("--nologo");

                using Process? process = Process.Start(psi);
                if (process == null)
                {
                    ShowError("dotnet を起動できませんでした(.NET SDK が必要です)。");
                    return;
                }
                string output = await process.StandardOutput.ReadToEndAsync()
                    + await process.StandardError.ReadToEndAsync();
                await process.WaitForExitAsync();

                if (process.ExitCode == 0)
                {
                    if (showSuccessToast)
                    {
                        // 実行中のランタイムは Game.dll を watch していて自動でホットリロードされる。
                        _toasts.Show(new Toast { Message = "C# スクリプトをビルドしました", Severity = ToastSeverity.Success });
                    }
                }
                else
                {
                    string firstError = "ビルド失敗";
                    foreach (string line in output.Split('\n'))
                    {
                        if (line.Contains("error", StringComparison.OrdinalIgnoreCase))
                        {
                            firstError = line.Trim();
                            break;
                        }
                    }
                    _toasts.Show(new Toast { Message = firstError, Severity = ToastSeverity.Error, Duration = TimeSpan.FromSeconds(8) });
                }
            }
            catch (Exception ex)
            {
                ShowError($"ビルド実行に失敗しました: {ex.Message}");
            }
        }

        // ===== Open in IDE =====

        private void OpenInIde()
        {
            // csproj/sln が無ければ用意してから開く(.cs が既にあるだけのプロジェクトでも IDE で開ける)。
            string? target = ScriptWorkspace.EnsureWorkspace();
            if (target == null)
            {
                ShowError("プロジェクトが開かれていません。");
                return;
            }
            // VS: 実行中インスタンス再利用 → devenv 起動。VS が見つからなければシェル既定(Rider 等)へ。
            if (!VisualStudioLauncher.OpenInSolution(target, filePath: null))
            {
                OpenWithShell(target);
            }
        }

        private static void OpenWithShell(string path)
        {
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }

        // ===== Attach C# Debugger =====

        /// <summary>実行中の VS のデバッガを埋め込みランタイムへワンクリックでアタッチする。
        /// DTE(COM)は VS ビジー時のリトライ込みで数秒かかり得るので専用 STA スレッドで行い、UI は塞がない。</summary>
        private void AttachVsDebugger()
        {
            if (!OperatingSystem.IsWindows())
            {
                ShowError("VS デバッガアタッチは Windows のみ対応です。");
                return;
            }
            int? pid = _runtimeProcess.RuntimeProcessId;
            if (pid == null)
            {
                ShowError("ランタイムが起動していません(▶ Play で起動してから実行してください)。");
                return;
            }
            string? solution = ScriptWorkspace.EnsureWorkspace();
            if (solution == null)
            {
                ShowError("プロジェクトが開かれていません。");
                return;
            }
            var thread = new System.Threading.Thread(() =>
            {
                VisualStudioLauncher.AttachResult result =
                    VisualStudioLauncher.AttachDebugger(solution, pid.Value);
                if (result == VisualStudioLauncher.AttachResult.NoVisualStudio)
                {
                    // VS が無ければ sln を開いておく(起動直後のインスタンスへは自動アタッチできないため案内に留める)。
                    VisualStudioLauncher.OpenInSolution(solution, filePath: null);
                }
                Dispatcher.UIThread.Post(() => _toasts.Show(result switch
                {
                    VisualStudioLauncher.AttachResult.Attached => new Toast
                    {
                        Message = $"Visual Studio デバッガをアタッチしました(PID {pid.Value})",
                        Severity = ToastSeverity.Success,
                    },
                    VisualStudioLauncher.AttachResult.NoVisualStudio => new Toast
                    {
                        Message = "実行中の Visual Studio が無いためソリューションを開きました。VS 起動後にもう一度実行してください。",
                        Severity = ToastSeverity.Info,
                        Duration = TimeSpan.FromSeconds(8),
                    },
                    _ => new Toast
                    {
                        Message = "アタッチできませんでした(既にアタッチ済み? VS の「プロセスにアタッチ」から Zen-Entry を選ぶ手もあります)。",
                        Severity = ToastSeverity.Error,
                        Duration = TimeSpan.FromSeconds(8),
                    },
                }));
            });
            thread.SetApartmentState(System.Threading.ApartmentState.STA);
            thread.IsBackground = true;
            thread.Start();
        }

        // ===== schema のライブ反映 =====

        private void StartSchemaWatcher()
        {
            string schemaFile = EditorPaths.ScriptSchemaFile;
            string? directory = Path.GetDirectoryName(schemaFile);
            if (string.IsNullOrEmpty(directory))
            {
                return;
            }
            Directory.CreateDirectory(directory); // 初回(schema 未出力)でも watch できるように掘っておく
            _schemaWatcher = new FileSystemWatcher(directory, Path.GetFileName(schemaFile))
            {
                NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.FileName | NotifyFilters.Size,
            };
            FileSystemEventHandler onChanged = (_, _) => { _ = ApplySchemaOverlayAsync(); };
            _schemaWatcher.Changed += onChanged;
            _schemaWatcher.Created += onChanged;
            _schemaWatcher.EnableRaisingEvents = true;

            // 起動時に既存 schema があれば即適用(AppModule の起動時マージと同内容=冪等)。
            _ = ApplySchemaOverlayAsync();
        }

        private async Task ApplySchemaOverlayAsync()
        {
            try
            {
                await Task.Delay(200); // 書き込み完了待ち(ランタイム側は一括 File.Create なので短くてよい)
                string schemaFile = EditorPaths.ScriptSchemaFile;
                if (!File.Exists(schemaFile))
                {
                    return;
                }
                string json = await File.ReadAllTextAsync(schemaFile);
                if (json.Length == 0 || json == _lastAppliedSchema)
                {
                    return; // ランタイム再起動ごとの同一内容の再出力はトーストしない
                }
                var types = ReflectionSchemaLoader.ParseTypes(json);
                _lastAppliedSchema = json;
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    _registry.ApplyOverlay(types); // 読み手(Add Component/詳細パネル)は参照都度クエリ=次から見える
                    _toasts.Show(new Toast
                    {
                        Message = $"C# スクリプト型を更新しました({types.Count} 件)",
                        Severity = ToastSeverity.Info,
                    });
                });
            }
            catch
            {
                // 書き込み途中の読み失敗等は次のイベントで再適用される(watch 継続)。
            }
        }

        private void ShowError(string message)
        {
            _toasts.Show(new Toast { Message = message, Severity = ToastSeverity.Error });
        }
    }
}
