using System.Diagnostics;
using System.Runtime.InteropServices;
using ZenEngineSelection;

namespace ZenVersionSelector
{
    /// <summary>
    /// .znproj の入口(Docs/Design/ProjectLauncher.md §4)。
    ///   open &lt;znproj&gt;      決めたエンジンのエディタで開く(ダブルクリック。引数が .znproj だけでも open)
    ///   generate &lt;znproj&gt;  そのエンジンのソリューション生成を新しいコンソールで実行
    ///   switch &lt;znproj&gt; [--engine &lt;root&gt; | --clear]  個人の上書きを選び直す
    ///   register &lt;root&gt; / unregister &lt;root&gt; / list
    ///   install &lt;root&gt;    登録 + %LOCALAPPDATA%\Zen\Bin へコピー + 関連付け(Setup.bat が呼ぶ)
    ///   uninstall         関連付けを外す
    ///   --no-ui           窓を出さない(失敗は stderr + 非ゼロ終了)
    ///   --local-app-dir &lt;dir&gt;  Engines.json と共有 exe の置き場(既定 %LOCALAPPDATA%\Zen。テスト・スクリプト用)
    /// </summary>
    internal static class Program
    {
        [STAThread]
        private static int Main(string[] rawArgs)
        {
            AttachConsole(-1); // コマンドラインから呼ばれたら親のコンソールへ出す(無ければ何もしない)
            var args = rawArgs.ToList();
            bool noUi = args.Remove("--no-ui");
            var ui = new SelectorUi(noUi);
            try
            {
                s_localAppDir = TakeOption(args, "--local-app-dir") is { } dir ? Path.GetFullPath(dir) : LocalAppDir.Default();
                return Run(args, ui);
            }
            catch (EngineSelectionException ex)
            {
                ui.ShowError(ex.Message);
                return 1;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.ComponentModel.Win32Exception)
            {
                ui.ShowError(ex.ToString());
                return 1;
            }
        }

        private static string s_localAppDir = string.Empty;

        private static EngineRegistry Registry() => new(s_localAppDir);

        private static string? TakeOption(List<string> args, string name)
        {
            int index = args.IndexOf(name);
            if (index < 0)
            {
                return null;
            }
            if (index + 1 >= args.Count)
            {
                throw new EngineSelectionException($"{name} の後ろに値がありません。");
            }
            string value = args[index + 1];
            args.RemoveRange(index, 2);
            return value;
        }

        private static int Run(List<string> args, SelectorUi ui)
        {
            if (args.Count == 0)
            {
                ui.ShowError(Usage);
                return 2;
            }
            string verb = args[0];
            if (verb.EndsWith(ProjectFile.Extension, StringComparison.OrdinalIgnoreCase))
            {
                return Open(ProjectFile.Load(verb), ui);
            }
            List<string> rest = args.Skip(1).ToList();
            switch (verb)
            {
                case "open":
                    return Open(ProjectFile.Load(Single(rest, "open <znproj>")), ui);
                case "generate":
                    return Generate(ProjectFile.Load(Single(rest, "generate <znproj>")), ui);
                case "switch":
                    return Switch(rest, ui);
                case "register":
                {
                    string root = Single(rest, "register <engineRoot>");
                    EngineRegistry registry = Registry();
                    bool added = registry.Register(root);
                    Console.Out.WriteLine(added ? $"登録しました: {EngineDescriptor.Load(root).Describe()}" : $"登録済みです: {root}");
                    return 0;
                }
                case "unregister":
                {
                    string root = Single(rest, "unregister <engineRoot>");
                    bool removed = Registry().Unregister(root);
                    Console.Out.WriteLine(removed ? $"登録を外しました: {root}" : $"登録されていません: {root}");
                    return 0;
                }
                case "list":
                {
                    EngineRegistry registry = Registry();
                    IReadOnlyList<RegisteredEngine> engines = registry.ReadEngines();
                    Console.Out.WriteLine($"{registry.FilePath}:");
                    foreach (RegisteredEngine engine in engines)
                    {
                        Console.Out.WriteLine("  " + engine.Describe());
                    }
                    if (engines.Count == 0)
                    {
                        Console.Out.WriteLine("  (登録なし)");
                    }
                    return 0;
                }
                case "install":
                    return Install(Single(rest, "install <engineRoot>"));
                case "uninstall":
                    Installer.Unassociate();
                    Console.Out.WriteLine("関連付けを外しました(Engines.json と配置した exe は残します)。");
                    return 0;
                default:
                    ui.ShowError($"知らないコマンドです: {verb}{Environment.NewLine}{Usage}");
                    return 2;
            }
        }

        private const string Usage =
            "使い方: ZenVersionSelector [--no-ui] [--local-app-dir <dir>] <open|generate|switch> <project.znproj> | register|unregister|install <engineRoot> | list | uninstall";

        private static string Single(List<string> rest, string usage)
        {
            if (rest.Count != 1)
            {
                throw new EngineSelectionException($"引数が違います: {usage}");
            }
            return rest[0];
        }

        /// <summary>エンジンを決める。同じ版が複数なら選ばせて個人の上書きへ保存する(次からは聞かない)。</summary>
        private static EngineDescriptor ResolveOrChoose(ProjectFile project, SelectorUi ui)
        {
            EngineResolution resolution = EngineResolver.Resolve(project, Registry());
            if (!resolution.IsAmbiguous)
            {
                return resolution.Engine!;
            }
            IReadOnlyList<EngineDescriptor> candidates = resolution.Candidates;
            int? chosen = ui.Choose(
                $"エンジン {project.EngineVersion} が複数登録されています。{Path.GetFileName(project.Path)} を開くエンジンを選んでください(この PC だけに保存します)。",
                candidates.Select(c => c.Describe()).ToArray());
            if (chosen is not int index)
            {
                throw new EngineSelectionException(
                    $"エンジン {project.EngineVersion} が複数登録されていて決められません(switch --engine <root> で選んでください):"
                    + Environment.NewLine + string.Join(Environment.NewLine, candidates.Select(c => "  " + c.Describe())));
            }
            EngineSelectionOverride.Write(project, candidates[index].Root);
            return candidates[index];
        }

        private static int Open(ProjectFile project, SelectorUi ui)
        {
            EngineDescriptor engine = ResolveOrChoose(project, ui);
            string editor = engine.FindEditor();
            var start = new ProcessStartInfo(editor) { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(editor)! };
            start.ArgumentList.Add("--project");
            start.ArgumentList.Add(project.Path);
            Process.Start(start)?.Dispose();
            return 0;
        }

        private static int Generate(ProjectFile project, SelectorUi ui)
        {
            EngineDescriptor engine = ResolveOrChoose(project, ui);
            if (string.IsNullOrEmpty(engine.GenerateProjectFiles))
            {
                throw new EngineSelectionException($"エンジン {engine.Describe()} の Engine.json に generateProjectFiles がありません。");
            }
            string script = Path.GetFullPath(Path.Combine(engine.Root, engine.GenerateProjectFiles));
            if (!File.Exists(script))
            {
                throw new EngineSelectionException($"ソリューション生成のスクリプトがありません: {script}");
            }
            // 新しいコンソールで動かす(進み具合と結果が見える。スクリプトは対話時に最後で止まる)。
            Process.Start(new ProcessStartInfo(script) { UseShellExecute = true, WorkingDirectory = engine.Root })?.Dispose();
            return 0;
        }

        private static int Switch(List<string> rest, SelectorUi ui)
        {
            if (rest.Count == 0)
            {
                throw new EngineSelectionException("引数が違います: switch <znproj> [--engine <root> | --clear]");
            }
            ProjectFile project = ProjectFile.Load(rest[0]);
            List<string> options = rest.Skip(1).ToList();
            if (options.Count == 1 && options[0] == "--clear")
            {
                bool cleared = EngineSelectionOverride.Clear(project);
                Console.Out.WriteLine(cleared ? "個人の上書きを消しました。" : "個人の上書きはありません。");
                return 0;
            }
            if (options.Count == 2 && options[0] == "--engine")
            {
                EngineDescriptor engine = EngineDescriptor.Load(options[1]);
                EngineSelectionOverride.Write(project, engine.Root);
                Console.Out.WriteLine($"{project.Path} を {engine.Describe()} で開くようにしました(この PC だけ)。");
                return 0;
            }
            if (options.Count != 0)
            {
                throw new EngineSelectionException("引数が違います: switch <znproj> [--engine <root> | --clear]");
            }

            // 選べるもの = 登録済み + 親フォルダのエンジン(未登録でも)。版が違っても選べる(互換は約束しないが止めない)。
            var engines = new List<EngineDescriptor>();
            foreach (RegisteredEngine registered in Registry().ReadEngines())
            {
                if (registered.Descriptor is { } d && !engines.Any(e => SamePath(e.Root, d.Root)))
                {
                    engines.Add(d);
                }
            }
            for (DirectoryInfo? dir = new DirectoryInfo(project.Directory); dir is not null; dir = dir.Parent)
            {
                if (EngineDescriptor.Exists(dir.FullName))
                {
                    EngineDescriptor ancestor = EngineDescriptor.Load(dir.FullName);
                    if (!engines.Any(e => SamePath(e.Root, ancestor.Root)))
                    {
                        engines.Add(ancestor);
                    }
                    break;
                }
            }
            bool hasOverride = EngineSelectionOverride.Read(project) is not null;
            var items = new List<string>();
            if (hasOverride)
            {
                items.Add("(個人の上書きを消して自動で決める)");
            }
            items.AddRange(engines.Select(e => e.Describe()));
            if (items.Count == 0)
            {
                throw new EngineSelectionException("選べるエンジンがありません(エンジンのリポジトリで Setup.bat を実行すると登録されます)。");
            }
            int? chosen = ui.Choose(
                $"{Path.GetFileName(project.Path)}(エンジン {project.EngineVersion} 用)を開くエンジンを選んでください(この PC だけに保存します)。",
                items);
            if (chosen is not int index)
            {
                if (ui.NoUi)
                {
                    throw new EngineSelectionException(
                        "--no-ui では一覧から選べません。switch <znproj> --engine <root> か --clear を指定してください。選べるもの:"
                        + Environment.NewLine + string.Join(Environment.NewLine, engines.Select(e => "  " + e.Describe())));
                }
                return 0; // 取り消し
            }
            if (hasOverride && index == 0)
            {
                EngineSelectionOverride.Clear(project);
                return 0;
            }
            EngineSelectionOverride.Write(project, engines[index - (hasOverride ? 1 : 0)].Root);
            return 0;
        }

        private static int Install(string engineRoot)
        {
            EngineRegistry registry = Registry();
            registry.Register(engineRoot);
            string self = Environment.ProcessPath ?? throw new EngineSelectionException("自分の exe の場所が取れません。");
            bool copied = Installer.CopySelf(self, s_localAppDir);
            string installed = Installer.InstalledExePath(s_localAppDir);
            Installer.Associate(installed);
            Console.Out.WriteLine($"登録: {EngineDescriptor.Load(engineRoot).Describe()}");
            Console.Out.WriteLine($"選択ツール: {installed}{(copied ? "(更新しました)" : "(既に同じか新しい版)")}");
            Console.Out.WriteLine(".znproj を関連付けました。");
            return 0;
        }

        private static bool SamePath(string a, string b) =>
            string.Equals(Path.GetFullPath(a).TrimEnd('\\', '/'), Path.GetFullPath(b).TrimEnd('\\', '/'), StringComparison.OrdinalIgnoreCase);

        [DllImport("kernel32.dll")]
        private static extern bool AttachConsole(int processId);
    }
}
