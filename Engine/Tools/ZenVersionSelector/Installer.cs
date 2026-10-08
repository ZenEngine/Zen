using System.Runtime.InteropServices;
using Microsoft.Win32;
using ZenEngineSelection;

namespace ZenVersionSelector
{
    /// <summary>共有の置き場(<c>&lt;localAppDir&gt;\Bin</c>)への配置と、.znproj の関連付け(HKCU。<see cref="FileAssociation"/>)。</summary>
    internal static class Installer
    {
        public const string ExeName = "ZenVersionSelector.exe";

        public static string InstalledExePath(string localAppDir) => Path.Combine(localAppDir, "Bin", ExeName);

        /// <summary>
        /// 自分を共有の置き場へコピーする(置き場のものより更新日時が新しいときだけ。古いビルドで上書きしない)。
        /// 戻り値 = コピーしたか。
        /// </summary>
        public static bool CopySelf(string sourceExe, string localAppDir)
        {
            string target = InstalledExePath(localAppDir);
            if (string.Equals(Path.GetFullPath(sourceExe), Path.GetFullPath(target), StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
            if (File.Exists(target) && File.GetLastWriteTimeUtc(target) >= File.GetLastWriteTimeUtc(sourceExe))
            {
                return false;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            try
            {
                File.Copy(sourceExe, target, overwrite: true);
            }
            catch (IOException ex)
            {
                throw new EngineSelectionException($"{target} を更新できません(実行中の可能性があります): {ex.Message}", ex);
            }
            return true;
        }

        public static void Associate(string exe)
        {
            using (RegistryKey classes = FileAssociation.OpenUserClasses())
            {
                FileAssociation.Associate(classes, exe);
            }
            NotifyShell();
        }

        public static void Unassociate()
        {
            using (RegistryKey classes = FileAssociation.OpenUserClasses())
            {
                FileAssociation.Unassociate(classes);
            }
            NotifyShell();
        }

        private static void NotifyShell() => SHChangeNotify(0x08000000 /* SHCNE_ASSOCCHANGED */, 0, IntPtr.Zero, IntPtr.Zero);

        [DllImport("shell32.dll")]
        private static extern void SHChangeNotify(int eventId, uint flags, IntPtr item1, IntPtr item2);
    }
}
