using System;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// メニューの作法の逸脱をソースで止める。チェック付きメニュー項目は <c>ZenEditor.Controls.CheckMenuItem</c> を通す
    /// (押しても閉じない・表示は状態の真実から読み直す)。MenuItem に直接 <c>MenuItemToggleType.CheckBox</c> を
    /// 書くと、閉じる・組んだ時点の値を捕まえて開いたままの 2 回目が逆になる、が再発する。
    /// ラジオ(択一の選択)は選んだら閉じるのが正しいので対象外。
    /// </summary>
    public sealed class MenuConventionTests
    {
        /// <summary>エディタのソース(Engine/Sources/Editor)。このテストのソースの位置から辿る = 出力先に依らない。</summary>
        private static string EditorSourceRoot([CallerFilePath] string thisFile = "") =>
            Path.GetFullPath(Path.Combine(Path.GetDirectoryName(thisFile)!, ".."));

        [Fact]
        public void CheckBoxMenuItems_AreBuiltOnlyThroughCheckMenuItem()
        {
            string root = EditorSourceRoot();
            Assert.True(Directory.Exists(Path.Combine(root, "ZenEditor.UI")), root);
            string[] offenders = Directory.EnumerateFiles(root, "*.*", SearchOption.AllDirectories)
                .Where(f => f.EndsWith(".cs", StringComparison.Ordinal) || f.EndsWith(".axaml", StringComparison.Ordinal))
                .Where(f => !f.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
                    .Any(part => part is "obj" or "bin" or "ZenEditor.Tests" or "ZenEditor.UITests"))
                .Where(f => Path.GetFileName(f) != "CheckMenuItem.cs")
                .Where(f =>
                {
                    string text = File.ReadAllText(f);
                    return text.Contains("MenuItemToggleType.CheckBox", StringComparison.Ordinal)
                        || text.Contains("ToggleType=\"CheckBox\"", StringComparison.Ordinal);
                })
                .Select(f => Path.GetRelativePath(root, f))
                .ToArray();
            Assert.True(offenders.Length == 0,
                "チェック付きメニュー項目は ZenEditor.Controls.CheckMenuItem(MakeCheckable / Create)で作る: " + string.Join(", ", offenders));
        }

        /// <summary>
        /// メニューを開くボタンは DropDownButton(▾ が付く = 押すとメニューが出ると分かる)。素の Button に Flyout を付けると
        /// ▾ が出ない(表示フラグの目のボタンで実際にそうなっていた)。
        /// </summary>
        [Fact]
        public void MenuOpeningButtons_AreDropDownButtons()
        {
            string root = EditorSourceRoot();
            string[] offenders = Directory.EnumerateFiles(root, "*.axaml", SearchOption.AllDirectories)
                .Where(f => !f.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
                    .Any(part => part is "obj" or "bin" or "ZenEditor.Tests" or "ZenEditor.UITests"))
                .Where(f => File.ReadAllText(f).Contains("<Button.Flyout>", StringComparison.Ordinal))
                .Select(f => Path.GetRelativePath(root, f))
                .ToArray();
            Assert.True(offenders.Length == 0,
                "メニューを開くボタンは DropDownButton にする(素の Button + Flyout は ▾ が出ない): " + string.Join(", ", offenders));
        }
    }
}
