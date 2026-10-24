using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using ZenEditor.UI;

namespace ZenEditor.Platform.Windows.Ui
{
    /// <summary>
    /// <see cref="IShellService"/> の Windows 実装。
    /// Process.Start("explorer.exe", ...) は子プロセスを抱えて閉じても残ることがあるため、
    /// Windows シェル API を直接呼んで既存のシェル(explorer)に処理させる。
    /// </summary>
    [SupportedOSPlatform("windows")]
    public sealed class WindowsShellService : IShellService
    {
        public void Reveal(string path)
        {
            if (!OperatingSystem.IsWindows() || string.IsNullOrEmpty(path))
            {
                return;
            }

            // シェル API はバックスラッシュ区切りを期待する。
            path = path.Replace('/', '\\');

            try
            {
                if (Directory.Exists(path))
                {
                    OpenFolder(path);
                }
                else if (File.Exists(path))
                {
                    SelectInFolder(path);
                }
            }
            catch
            {
                // ベストエフォート。失敗してもエディタは継続。
            }
        }

        public void Open(string pathOrUrl)
        {
            if (!OperatingSystem.IsWindows() || string.IsNullOrEmpty(pathOrUrl))
            {
                return;
            }
            try
            {
                // ShellExecute("open") 経由なのでこちらでプロセスを保持しない。
                ShellExecuteW(IntPtr.Zero, "open", pathOrUrl, null, null, SW_SHOWNORMAL);
            }
            catch
            {
                // ベストエフォート。失敗してもエディタは継続。
            }
        }

        private static void OpenFolder(string folderPath)
        {
            // ShellExecute("open") はシェル経由でフォルダを開く(こちらでプロセスを保持しない)。
            ShellExecuteW(IntPtr.Zero, "open", folderPath, null, null, SW_SHOWNORMAL);
        }

        private static void SelectInFolder(string filePath)
        {
            IntPtr pidl = ILCreateFromPathW(filePath);
            if (pidl == IntPtr.Zero)
            {
                return;
            }

            try
            {
                // pidlFolder にアイテム自身の絶対 PIDL、cidl=0 を渡すと
                // 親フォルダを開いてそのアイテムを選択する(シェル標準の手法)。
                SHOpenFolderAndSelectItems(pidl, 0, IntPtr.Zero, 0);
            }
            finally
            {
                ILFree(pidl);
            }
        }

        private const int SW_SHOWNORMAL = 1;

        // CsWin32 でも出せるが、PIDL 系は unsafe ポインタ型になるため DllImport の方が素直(挙動は同一)。
        [DllImport("shell32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr ShellExecuteW(
            IntPtr hwnd, string? lpOperation, string lpFile, string? lpParameters, string? lpDirectory, int nShowCmd);

        [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr ILCreateFromPathW(string pszPath);

        [DllImport("shell32.dll")]
        private static extern int SHOpenFolderAndSelectItems(IntPtr pidlFolder, uint cidl, IntPtr apidl, uint dwFlags);

        [DllImport("shell32.dll")]
        private static extern void ILFree(IntPtr pidl);
    }
}
