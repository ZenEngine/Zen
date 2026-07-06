using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;

namespace ZenEditor.App.Shell
{
    /// <summary>
    /// エクスプローラでフォルダを開く/ファイルを選択表示する。
    /// Process.Start("explorer.exe", ...) は子プロセスを抱えて閉じても残ることがあるため、
    /// Windows シェル API を直接呼んで既存のシェル(explorer)に処理させる。
    /// </summary>
    [SupportedOSPlatform("windows")]
    public static class WindowsExplorer
    {
        /// <summary>フォルダなら開く、ファイルならその親フォルダを開いて選択する。</summary>
        public static void Reveal(string path)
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

        /// <summary>
        /// ファイル/URL を OS の関連付けアプリで開く(例: .wpix→PIX、http(s)→既定ブラウザ)。
        /// ShellExecute("open") 経由なのでこちらでプロセスを保持しない。ベストエフォート。
        /// </summary>
        public static void Open(string pathOrUrl)
        {
            if (!OperatingSystem.IsWindows() || string.IsNullOrEmpty(pathOrUrl))
            {
                return;
            }
            try
            {
                ShellExecuteW(IntPtr.Zero, "open", pathOrUrl, null, null, SW_SHOWNORMAL);
            }
            catch
            {
                // ベストエフォート。失敗してもエディタは継続。
            }
        }

        private static void OpenFolder(string folderPath)
        {
            // ShellExecute("open") はシェル経由でフォルダを開く（こちらでプロセスを保持しない）。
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
                // 親フォルダを開いてそのアイテムを選択する（シェル標準の手法）。
                SHOpenFolderAndSelectItems(pidl, 0, IntPtr.Zero, 0);
            }
            finally
            {
                ILFree(pidl);
            }
        }

        private const int SW_SHOWNORMAL = 1;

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
