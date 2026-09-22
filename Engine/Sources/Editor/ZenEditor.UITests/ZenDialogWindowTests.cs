using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>
    /// エディタ共通ダイアログ(<see cref="ZenDialogWindow"/>)の契約。見た目そのものは検証できないので、
    /// 「全ダイアログで揃っているはずの約束」= 自前クローム・ボタンの幅と既定/キャンセルの結線・並び順を固定する。
    /// </summary>
    public class ZenDialogWindowTests
    {
        [AvaloniaFact]
        public void UsesOwnChromeInsteadOfTheOsTitleBar()
        {
            // OS のタイトルバー(Windows 11 の白いキャプション)が暗い本体に乗ると「別アプリの窓」に見える。
            var dialog = new ZenDialogWindow();
            Assert.True(dialog.ExtendClientAreaToDecorationsHint);
            Assert.False(dialog.ShowInTaskbar);
            Assert.False(dialog.CanResize); // 既定は固定サイズ(一覧を持つダイアログだけ個別に true にする)
        }

        [AvaloniaFact]
        public void ButtonsShareWidthAndWireDefaultAndCancel()
        {
            var dialog = new ZenDialogWindow();
            dialog.SetBody(new TextBlock { Text = "body" });
            Button primary = dialog.AddButton("OK", ZenDialogButtonKind.Primary);
            Button secondary = dialog.AddButton("その他");
            Button cancel = dialog.AddButton("キャンセル", ZenDialogButtonKind.Cancel);

            // 幅が揃う(ラベル長でボタン幅がばらつかない)。
            Assert.Equal(96, primary.MinWidth);
            Assert.Equal(96, secondary.MinWidth);

            // Enter = Primary / Esc = Cancel。二役を兼ねない。
            Assert.True(primary.IsDefault);
            Assert.False(primary.IsCancel);
            Assert.True(cancel.IsCancel);
            Assert.False(cancel.IsDefault);
            Assert.False(secondary.IsDefault);
            Assert.False(secondary.IsCancel);

            // 追加順 = 左から右の並び(呼び出し側が並びを決める)。
            Assert.Equal(new[] { primary, secondary, cancel }, dialog.Buttons);
        }

        [AvaloniaFact]
        public void PrebuiltButtonKeepsItsStateAndGetsTheSharedWidth()
        {
            // 有効/無効を他所で制御するボタン(置換先が決まるまで無効 等)もフッタの作法に揃える。
            var dialog = new ZenDialogWindow();
            var replace = new Button { Content = "参照を置換して削除", IsEnabled = false };
            dialog.AddButton(replace);

            Assert.Equal(96, replace.MinWidth);
            Assert.False(replace.IsEnabled);
            Assert.Single(dialog.Buttons);
        }
    }
}
