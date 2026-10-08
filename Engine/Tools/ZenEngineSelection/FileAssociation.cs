using System.Runtime.Versioning;
using Microsoft.Win32;

namespace ZenEngineSelection
{
    /// <summary>
    /// .znproj の関連付け(ダブルクリック・右クリックメニュー)。Windows の仕組み上レジストリにしか書けないので、ここに書くのはこれだけ
    /// (中身は JSON)。書く先は呼び手が渡す Classes のキー(本番 = HKCU\Software\Classes。管理者権限不要。テスト = 一時キー)。
    /// install 前に別の関連付けがあれば覚えておき、uninstall で戻す。
    /// </summary>
    [SupportedOSPlatform("windows")]
    public static class FileAssociation
    {
        public const string ProgId = "Zen.Project";
        private const string PreviousValue = "ZenPreviousDefault"; // install 前の .znproj の既定(戻す先)
        private const string HadPreviousValue = "ZenHadPreviousDefault";

        public static RegistryKey OpenUserClasses() =>
            Registry.CurrentUser.CreateSubKey(@"Software\Classes")
            ?? throw new EngineSelectionException(@"HKCU\Software\Classes を開けません。");

        /// <summary>.znproj を <paramref name="exe"/> に関連付ける。再 install しても、最初に覚えた元の関連付けは上書きしない。</summary>
        public static void Associate(RegistryKey classes, string exe)
        {
            using RegistryKey ext = classes.CreateSubKey(ProjectFile.Extension);
            object? current = ext.GetValue(string.Empty);
            using (RegistryKey prog = classes.CreateSubKey(ProgId))
            {
                if (current as string != ProgId)
                {
                    // 初回(または他のツールに奪われた後): 今の既定を戻す先として覚える。
                    prog.SetValue(HadPreviousValue, current is null ? 0 : 1, RegistryValueKind.DWord);
                    if (current is not null)
                    {
                        prog.SetValue(PreviousValue, current);
                    }
                    else
                    {
                        prog.DeleteValue(PreviousValue, throwOnMissingValue: false);
                    }
                }
                prog.SetValue(string.Empty, "Zen Project");
                using (RegistryKey icon = prog.CreateSubKey("DefaultIcon"))
                {
                    icon.SetValue(string.Empty, $"\"{exe}\",0");
                }
                using RegistryKey shell = prog.CreateSubKey("shell");
                shell.SetValue(string.Empty, "open");
                AddVerb(shell, "open", "Open with Zen Editor", exe, "open");
                AddVerb(shell, "generate", "Generate Project Files", exe, "generate");
                AddVerb(shell, "switch", "Switch Zen Engine...", exe, "switch");
            }
            ext.SetValue(string.Empty, ProgId);
        }

        /// <summary>
        /// 関連付けを外す。.znproj がまだ自分を指していれば install 前の既定に戻す(無かったなら既定を消す)。
        /// 他のツールが後から関連付けを取っていれば、そちらには触らない。
        /// </summary>
        public static void Unassociate(RegistryKey classes)
        {
            object? previous = null;
            bool hadPrevious = false;
            using (RegistryKey? prog = classes.OpenSubKey(ProgId))
            {
                if (prog is not null)
                {
                    previous = prog.GetValue(PreviousValue);
                    hadPrevious = prog.GetValue(HadPreviousValue) is int had && had != 0;
                }
            }
            using (RegistryKey? ext = classes.OpenSubKey(ProjectFile.Extension, writable: true))
            {
                if (ext is not null && ext.GetValue(string.Empty) as string == ProgId)
                {
                    if (hadPrevious && previous is not null)
                    {
                        ext.SetValue(string.Empty, previous);
                    }
                    else
                    {
                        ext.DeleteValue(string.Empty, throwOnMissingValue: false);
                    }
                }
            }
            classes.DeleteSubKeyTree(ProgId, throwOnMissingSubKey: false);
        }

        private static void AddVerb(RegistryKey shell, string verb, string label, string exe, string command)
        {
            using RegistryKey key = shell.CreateSubKey(verb);
            key.SetValue(string.Empty, label);
            using RegistryKey cmd = key.CreateSubKey("command");
            cmd.SetValue(string.Empty, $"\"{exe}\" {command} \"%1\"");
        }
    }
}
