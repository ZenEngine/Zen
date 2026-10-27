using System;
using System.Collections.Generic;
using System.ComponentModel.Design;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using EnvDTE;
using EnvDTE80;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;
using Process = EnvDTE.Process;

namespace Zen.VisualStudio
{
    /// <summary>
    /// Debug > Attach to Zen。動いている Zen のランタイムへ .NET のデバッガをアタッチする(Docs/Design/VisualStudioExtension.md)。
    ///
    /// 相手の選び方: 候補が 1 つならそれ。複数なら、開いているソリューションが配下にあるプロジェクトのランタイム
    /// (<Project>/<Name>.Game.sln を開いている VS はそのプロジェクトのランタイム)を優先し、まだ絞れなければ一覧から選ぶ。
    /// エンジンは必ず .NET(CoreCLR)を明示する。Zen-Entry はネイティブ exe が CoreCLR を in-process で持つので、
    /// 自動選択だとネイティブエンジンになり C# のブレークポイントが効かない。
    /// </summary>
    internal sealed class AttachToZenCommand
    {
        /// <summary>ZenCommands.vsct の guidZenCmdSet / AttachToZenCommandId と一致させる。</summary>
        public static readonly Guid CommandSet = new Guid("A1E2C3D4-5F60-4718-8B9C-0D1E2F3A4B5C");
        public const int CommandId = 0x0100;
        /// <summary>VS の ActivityLog(devenv /log)に残すときの source 名。</summary>
        private const string LogSource = "Zen.VisualStudio";

        private readonly AsyncPackage _package;

        private AttachToZenCommand(AsyncPackage package) => _package = package;

        public static async Task InitializeAsync(AsyncPackage package)
        {
            await package.JoinableTaskFactory.SwitchToMainThreadAsync(package.DisposalToken);
            var commandService = (OleMenuCommandService?)await package.GetServiceAsync(typeof(IMenuCommandService));
            if (commandService == null)
            {
                return;
            }
            var command = new AttachToZenCommand(package);
            commandService.AddCommand(new OleMenuCommand(
                (sender, args) => command.Execute(), new CommandID(CommandSet, CommandId)));
        }

        private void Execute()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            ActivityLog.LogInformation(LogSource, "Attach to Zen: start");
            var dte = (DTE2?)Package.GetGlobalService(typeof(DTE));
            if (dte == null)
            {
                ShowMessage("Visual Studio の DTE を取得できませんでした。", OLEMSGICON.OLEMSGICON_CRITICAL);
                return;
            }
            try
            {
                IReadOnlyList<ZenRuntime> runtimes = ZenRuntimeFinder.Find();
                ActivityLog.LogInformation(LogSource, $"runtimes: {runtimes.Count} [{string.Join(" / ", runtimes.Select(r => r.Describe()))}]");
                if (runtimes.Count == 0)
                {
                    ShowMessage(
                        $"動いている Zen のランタイム({ZenRuntimeFinder.ProcessName})が見つかりません。\n"
                        + "Zen エディタ(ビューポートのランタイム)か Standalone のゲームを先に起動してください。",
                        OLEMSGICON.OLEMSGICON_INFO);
                    return;
                }
                HashSet<int> debugged = DebuggedProcessIds(dte);
                ZenRuntime? target = Choose(runtimes, dte.Solution?.FullName, debugged);
                if (target == null)
                {
                    return; // 一覧でキャンセル
                }
                if (debugged.Contains(target.ProcessId))
                {
                    dte.StatusBar.Text = $"Zen: already attached ({target.Describe()})";
                    return;
                }
                string engine = PickManagedEngineName(dte);
                ActivityLog.LogInformation(LogSource, $"target: {target.Describe()} engine: {engine}");
                Attach(dte, target, engine);
                ActivityLog.LogInformation(LogSource, "attached");
                dte.StatusBar.Text = $"Zen: attached ({engine}) to {target.Describe()}";
            }
            catch (COMException e)
            {
                ActivityLog.LogError(LogSource, e.ToString());
                ShowMessage($"アタッチできませんでした。\n{e.Message}\n(HRESULT 0x{e.HResult:X8})", OLEMSGICON.OLEMSGICON_CRITICAL);
            }
            catch (Exception e)
            {
                ActivityLog.LogError(LogSource, e.ToString());
                ShowMessage($"アタッチできませんでした。\n{e.GetType().Name}: {e.Message}", OLEMSGICON.OLEMSGICON_CRITICAL);
            }
        }

        /// <summary>候補から相手を決める。null = ユーザーがキャンセル。</summary>
        internal static ZenRuntime? Choose(IReadOnlyList<ZenRuntime> runtimes, string? solutionPath, HashSet<int> debugged)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            if (runtimes.Count == 1)
            {
                return runtimes[0];
            }
            // 開いているソリューションのプロジェクトのランタイム(未アタッチ)が 1 つだけならそれ
            List<ZenRuntime> own = runtimes.Where(r => r.ContainsPath(solutionPath) && !debugged.Contains(r.ProcessId)).ToList();
            if (own.Count == 1)
            {
                return own[0];
            }
            IReadOnlyList<ZenRuntime> candidates = own.Count > 1 ? own : runtimes;
            return RuntimePickerWindow.Show(candidates, debugged);
        }

        private static HashSet<int> DebuggedProcessIds(DTE2 dte)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            var set = new HashSet<int>();
            Processes? processes = dte.Debugger.DebuggedProcesses;
            if (processes == null)
            {
                return set;
            }
            foreach (Process process in processes)
            {
                set.Add(process.ProcessID);
            }
            return set;
        }

        /// <summary>.NET(CoreCLR)のデバッグエンジン。VS の既定トランスポートの一覧に無いときの既知の値。</summary>
        private static readonly Guid CoreClrEngineGuid = new Guid("2E36F1D4-B23C-435D-AB41-18E608940038");
        private const string CoreClrEngineName = "Managed (.NET Core, .NET 5+)";

        /// <summary>
        /// .NET(CoreCLR)のエンジンを VS から引く。名前は版で揺れるので、既定トランスポートのエンジン一覧から
        /// ".NET Core" / "CoreCLR" を含むものを選ぶ(見つからなければ既知の名前と GUID)。
        /// </summary>
        internal static (string Name, Guid Id) PickManagedEngine(DTE2 dte)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            try
            {
                var debugger = (Debugger2)dte.Debugger;
                Transport transport = debugger.Transports.Item("Default");
                foreach (Engine engine in transport.Engines)
                {
                    string name = engine.Name ?? "";
                    if (name.IndexOf(".NET Core", StringComparison.OrdinalIgnoreCase) >= 0
                        || name.IndexOf("CoreCLR", StringComparison.OrdinalIgnoreCase) >= 0)
                    {
                        return (name, Guid.TryParse(engine.ID, out Guid id) ? id : CoreClrEngineGuid);
                    }
                }
            }
            catch (COMException)
            {
                // 一覧が取れない版は既知の値で試す
            }
            return (CoreClrEngineName, CoreClrEngineGuid);
        }

        private static string PickManagedEngineName(DTE2 dte)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            return PickManagedEngine(dte).Name;
        }

        /// <summary>
        /// アタッチ。拡張の正規 API(IVsDebugger4.LaunchDebugTargets4、DLO_AlreadyRunning + エンジン GUID 明示)を先に使い、
        /// 失敗したら DTE の Process2.Attach2(エンジン名)で再試行する。どちらも失敗なら最後の例外を投げる。
        /// VS 18.7 で確認: IVsDebugger4 は pDebugEngines(GUID 配列)と DBGLAUNCH_WaitForAttachComplete を渡したときだけ通る
        /// (guidLaunchDebugEngine だけだと 0x89710080 / E_INVALIDARG)。Process2.Attach2 は in-proc でも 0x8971001E で失敗した。
        /// </summary>
        private static void Attach(DTE2 dte, ZenRuntime target, string engineName)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            (string name, Guid id) = PickManagedEngine(dte);
            Exception? last = null;
            try
            {
                AttachWithVsDebugger(target, id);
                ActivityLog.LogInformation(LogSource, $"attached via IVsDebugger4 (engine {name} {id:B})");
                return;
            }
            catch (Exception e)
            {
                ActivityLog.LogWarning(LogSource, $"IVsDebugger4 attach failed: {e}");
                last = e;
            }
            try
            {
                AttachWithDte(dte, target.ProcessId, name);
                ActivityLog.LogInformation(LogSource, $"attached via DTE Process2.Attach2 ({name})");
                return;
            }
            catch (Exception e)
            {
                ActivityLog.LogWarning(LogSource, $"DTE attach failed: {e}");
                last = e;
            }
            throw last;
        }

        private static void AttachWithVsDebugger(ZenRuntime target, Guid engine)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            var debugger = (IVsDebugger4?)Package.GetGlobalService(typeof(SVsShellDebugger));
            if (debugger == null)
            {
                throw new InvalidOperationException("SVsShellDebugger(IVsDebugger4)を取得できません。");
            }
            IntPtr engines = Marshal.AllocCoTaskMem(Marshal.SizeOf<Guid>());
            try
            {
                Marshal.StructureToPtr(engine, engines, false);
                var info = new VsDebugTargetInfo4
                {
                    dlo = (uint)DEBUG_LAUNCH_OPERATION.DLO_AlreadyRunning,
                    dwProcessId = (uint)target.ProcessId,
                    bstrExe = target.ExecutablePath,
                    guidLaunchDebugEngine = engine,
                    dwDebugEngineCount = 1,
                    pDebugEngines = engines,
                    LaunchFlags = (uint)__VSDBGLAUNCHFLAGS.DBGLAUNCH_WaitForAttachComplete,
                };
                var results = new VsDebugTargetProcessInfo[1];
                debugger.LaunchDebugTargets4(1, new[] { info }, results); // 失敗は COMException
            }
            finally
            {
                Marshal.FreeCoTaskMem(engines);
            }
        }

        private static void AttachWithDte(DTE2 dte, int processId, string engineName)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            foreach (Process process in dte.Debugger.LocalProcesses)
            {
                if (process.ProcessID != processId)
                {
                    continue;
                }
                // in-proc なので Process2 へのキャストは QueryInterface で通る(別プロセスの DTE では COM 登録の都合で通らない)
                ((Process2)process).Attach2(engineName);
                return;
            }
            throw new InvalidOperationException(
                $"PID {processId} が Visual Studio のプロセス一覧にありません(権限の違う(管理者の)プロセスは見えません)。");
        }

        private void ShowMessage(string message, OLEMSGICON icon)
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            VsShellUtilities.ShowMessageBox(_package, message, "Attach to Zen", icon,
                OLEMSGBUTTON.OLEMSGBUTTON_OK, OLEMSGDEFBUTTON.OLEMSGDEFBUTTON_FIRST);
        }
    }
}
