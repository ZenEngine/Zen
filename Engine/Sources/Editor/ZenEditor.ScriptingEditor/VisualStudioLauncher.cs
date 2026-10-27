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
