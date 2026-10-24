using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Runtime.Versioning;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# スクリプトを<b>ソリューションコンテキスト付き</b>で Visual Studio に開く(Unity の
    /// "Open C# Project" 相当)。単体 .cs のシェル起動は VS では Miscellaneous Files になり
    /// IntelliSense/ビルドが効かないため、必ず sln 経由で開く。
    ///
    /// 解決順:
    ///  1. 対象 sln を開いている実行中 VS インスタンス(ROT の DTE)を探し、そこでファイルを開く
    ///  2. 無ければ vswhere で devenv.exe を探し、`devenv &lt;sln&gt; &lt;file&gt;` で一発起動(競合レースなし)
    ///  3. どちらも不可なら false(呼び出し側がシェル起動へフォールバック)
    /// </summary>
    internal static class VisualStudioLauncher
    {
        /// <summary>sln のコンテキストで file を開く(file=null なら sln だけ)。開けなければ false。</summary>
        public static bool OpenInSolution(string solutionPath, string? filePath)
        {
            if (!OperatingSystem.IsWindows())
            {
                return false;
            }
            return TryOpenInRunningInstance(solutionPath, filePath) || TryLaunchDevenv(solutionPath, filePath);
        }

        public enum AttachResult
        {
            Attached,
            NoVisualStudio, // 実行中の VS が無い(呼び出し側が devenv 起動へフォールバック)
            Failed,         // VS はいるがアタッチできなかった(既にアタッチ済み/プロセス不可視/ビジー等)
        }

        /// <summary>
        /// 実行中の Visual Studio のデバッガを processId へマネージド(.NET Core)エンジンでアタッチする
        /// (Unity の "Attach to Unity" 相当)。対象 sln を開いているインスタンスを優先し、無ければ任意の
        /// インスタンスで試す。COM(DTE)を触るため STA スレッドから呼ぶこと。
        /// </summary>
        public static AttachResult AttachDebugger(string solutionPath, int processId)
        {
            if (!OperatingSystem.IsWindows())
            {
                return AttachResult.NoVisualStudio;
            }
            var matching = new List<object>();
            var others = new List<object>();
            try
            {
                foreach (object dteObject in EnumerateRunningDteInstances())
                {
                    bool matches = false;
                    try
                    {
                        dynamic dte = dteObject;
                        string openSolution = (string)dte.Solution.FullName;
                        matches = openSolution.Length > 0 && string.Equals(
                            Path.GetFullPath(openSolution), Path.GetFullPath(solutionPath),
                            StringComparison.OrdinalIgnoreCase);
                    }
                    catch (COMException)
                    {
                        // sln 名すら取れないビジーなインスタンスも、アタッチ先候補としては残す。
                    }
                    (matches ? matching : others).Add(dteObject);
                }
                if (matching.Count == 0 && others.Count == 0)
                {
                    return AttachResult.NoVisualStudio;
                }
                foreach (object dteObject in matching)
                {
                    if (TryAttachInInstance(dteObject, processId))
                    {
                        return AttachResult.Attached;
                    }
                }
                foreach (object dteObject in others)
                {
                    if (TryAttachInInstance(dteObject, processId))
                    {
                        return AttachResult.Attached;
                    }
                }
                return AttachResult.Failed;
            }
            catch (Exception)
            {
                return AttachResult.Failed;
            }
            finally
            {
                foreach (object dteObject in matching)
                {
                    Marshal.ReleaseComObject(dteObject);
                }
                foreach (object dteObject in others)
                {
                    Marshal.ReleaseComObject(dteObject);
                }
            }
        }

        [SupportedOSPlatform("windows")]
        private static bool TryAttachInInstance(object dteObject, int processId)
        {
            dynamic dte = dteObject;
            for (int attempt = 0; attempt < 3; attempt++)
            {
                try
                {
                    dynamic processes = dte.Debugger.LocalProcesses;
                    int count = (int)processes.Count;
                    for (int i = 1; i <= count; i++) // DTE のコレクションは 1 始まり
                    {
                        dynamic process = processes.Item(i);
                        if ((int)process.ProcessID != processId)
                        {
                            continue;
                        }
                        AttachManaged(process);
                        dte.MainWindow.Activate();
                        return true;
                    }
                    return false; // このインスタンスからは対象プロセスが見えない
                }
                catch (COMException)
                {
                    // VS ビジー(RPC_E_CALL_REJECTED)は少し待って再試行。
                    System.Threading.Thread.Sleep(250);
                }
            }
            return false;
        }

        /// <summary>
        /// マネージド(.NET Core)エンジンを明示してアタッチする。既定(自動)だとネイティブ exe(Zen-Entry が
        /// CoreCLR を in-process ホスト)にはネイティブエンジンが選ばれ、C# のブレークポイントが無効になるため。
        /// エンジン名は VS のバージョンで揺れるので新しい名前から順に試し、最後は自動選択へフォールバック。
        /// </summary>
        private static void AttachManaged(dynamic process)
        {
            foreach (string engine in new[] { "Managed (.NET Core, .NET 5+)", "Managed (CoreCLR)" })
            {
                try
                {
                    process.Attach2(engine);
                    return;
                }
                catch (COMException)
                {
                    // 次の候補へ
                }
            }
            process.Attach();
        }

        // ===== 1. 実行中インスタンス(ROT の "!VisualStudio.DTE.*" モニカ)を再利用する =====

        [SupportedOSPlatform("windows")]
        private static bool TryOpenInRunningInstance(string solutionPath, string? filePath)
        {
            try
            {
                foreach (object dteObject in EnumerateRunningDteInstances())
                {
                    try
                    {
                        dynamic dte = dteObject;
                        string openSolution = (string)dte.Solution.FullName;
                        if (!string.Equals(Path.GetFullPath(openSolution), Path.GetFullPath(solutionPath),
                                StringComparison.OrdinalIgnoreCase))
                        {
                            continue; // 別ソリューションのインスタンスに開くと Miscellaneous になるので対象外
                        }
                        if (filePath != null)
                        {
                            dte.ItemOperations.OpenFile(filePath);
                        }
                        dte.MainWindow.Activate();
                        return true;
                    }
                    catch (COMException)
                    {
                        // ビジー(RPC_E_CALL_REJECTED)や壊れた登録は飛ばして次のインスタンスへ。
                    }
                    finally
                    {
                        Marshal.ReleaseComObject(dteObject);
                    }
                }
            }
            catch (Exception)
            {
                // ROT 列挙自体の失敗は「実行中インスタンス無し」として扱う(devenv 起動へ)。
            }
            return false;
        }

        [DllImport("ole32.dll")]
        private static extern int GetRunningObjectTable(int reserved, out IRunningObjectTable rot);

        [DllImport("ole32.dll")]
        private static extern int CreateBindCtx(int reserved, out IBindCtx ctx);

        [SupportedOSPlatform("windows")]
        private static IEnumerable<object> EnumerateRunningDteInstances()
        {
            if (GetRunningObjectTable(0, out IRunningObjectTable rot) != 0)
            {
                yield break;
            }
            rot.EnumRunning(out IEnumMoniker enumMoniker);
            var monikers = new IMoniker[1];
            while (enumMoniker.Next(1, monikers, IntPtr.Zero) == 0)
            {
                string? displayName = null;
                try
                {
                    if (CreateBindCtx(0, out IBindCtx ctx) == 0)
                    {
                        monikers[0].GetDisplayName(ctx, null, out displayName);
                        Marshal.ReleaseComObject(ctx);
                    }
                }
                catch (COMException)
                {
                    // 表示名の取れないエントリは無視
                }
                if (displayName != null
                    && displayName.StartsWith("!VisualStudio.DTE", StringComparison.Ordinal)
                    && rot.GetObject(monikers[0], out object dte) == 0)
                {
                    yield return dte;
                }
                Marshal.ReleaseComObject(monikers[0]);
            }
        }

        // ===== 2. devenv.exe を直接起動(sln とファイルを同時に渡す=初回起動でも競合レース無し) =====

        private static bool TryLaunchDevenv(string solutionPath, string? filePath)
        {
            string? devenv = FindDevenv();
            if (devenv == null)
            {
                return false;
            }
            try
            {
                var psi = new ProcessStartInfo(devenv) { UseShellExecute = false };
                psi.ArgumentList.Add(solutionPath);
                if (filePath != null)
                {
                    psi.ArgumentList.Add(filePath);
                }
                return Process.Start(psi) != null;
            }
            catch (Exception)
            {
                return false;
            }
        }

        private static string? FindDevenv()
        {
            string? programFilesX86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)");
            if (string.IsNullOrEmpty(programFilesX86))
            {
                return null;
            }
            string vswhere = Path.Combine(programFilesX86, "Microsoft Visual Studio", "Installer", "vswhere.exe");
            if (!File.Exists(vswhere))
            {
                return null;
            }
            try
            {
                var psi = new ProcessStartInfo(vswhere)
                {
                    RedirectStandardOutput = true,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                };
                foreach (string arg in new[] { "-latest", "-prerelease", "-property", "productPath" })
                {
                    psi.ArgumentList.Add(arg);
                }
                using Process? process = Process.Start(psi);
                if (process == null)
                {
                    return null;
                }
                string output = process.StandardOutput.ReadToEnd().Trim();
                process.WaitForExit(5000);
                return output.Length > 0 && File.Exists(output) ? output : null;
            }
            catch (Exception)
            {
                return null;
            }
        }
    }
}
