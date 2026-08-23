using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// Custom ノードの <c>Code</c>(Slang コード)用の複数行エディタ。DetailPanel の拡張点
    /// (<see cref="PropertyEditorRegistry.RegisterEditor"/>)から差す — 基盤の string 編集子は
    /// 1 行 TextBox(高さ 22px)でコードが書けないため。確定は LostFocus(基盤の TextEditor と同じ規約)。
    /// 対象の判定は「プロパティ名 Code の string」— マテリアルエディタの DetailPanel にしか
    /// 登録されないので、この名前規約はエディタ内に閉じる。
    /// </summary>
    internal static class CodePropertyEditor
    {
        public static Control? Create(PropertyHandle handle)
        {
            if (handle.Desc.Name != "Code" || handle.Desc.Type.Kind != TypeKind.String)
            {
                return null; // 対象外 → 組み込み編集子へ委ねる
            }

            var textBox = new TextBox
            {
                Text = handle.GetString(),
                AcceptsReturn = true,
                AcceptsTab = true,
                TextWrapping = TextWrapping.NoWrap,
                FontFamily = new FontFamily("Cascadia Mono,Consolas,monospace"),
                FontSize = 12,
                MinHeight = 96,
                MaxHeight = 240,
                MinWidth = 200,
            };
            bool edited = false;
            textBox.TextChanged += (_, _) => edited = true;
            textBox.LostFocus += (_, _) =>
            {
                if (edited)
                {
                    handle.SetString(textBox.Text ?? string.Empty);
                    edited = false;
                }
            };
            // 外部変更(Undo 等)の再読込。入力中(フォーカス保持)は触らない。
            handle.ExternalChanged += () =>
            {
                if (!textBox.IsFocused)
                {
                    textBox.Text = handle.GetString();
                    edited = false;
                }
            };
            return textBox;
        }
    }
}
