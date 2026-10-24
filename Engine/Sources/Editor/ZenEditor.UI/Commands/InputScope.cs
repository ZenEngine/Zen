using Avalonia;
using Avalonia.Controls;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// コントロール部分木に「入力スコープ名」を付ける添付プロパティ。
    /// フォーカスがこの部分木にある間、その名前が文脈キー <c>focusedPanel</c> として扱われ、
    /// keymap の <c>When</c>（例: <c>focusedPanel == "Outliner"</c>）が文脈依存ショートカットを成立させる。
    /// 使い方: <c>ui:InputScope.Name="Outliner"</c>
    /// </summary>
    public static class InputScope
    {
        public const string FocusedPanelKey = "focusedPanel";

        public static readonly AttachedProperty<string?> NameProperty =
            AvaloniaProperty.RegisterAttached<Control, string?>("Name", typeof(InputScope));

        public static void SetName(Control control, string? value) => control.SetValue(NameProperty, value);

        public static string? GetName(Control control) => control.GetValue(NameProperty);

        /// <summary>要素から祖先方向に最も近いスコープ名を探す。フォーカス要素に対して呼ぶ。</summary>
        public static string? ResolveFrom(Visual? from) =>
            ResolveControlFrom(from) is { } c ? GetName(c) : null;

        /// <summary>要素から祖先方向に最も近い、スコープ名を持つコントロールを探す。</summary>
        public static Control? ResolveControlFrom(Visual? from)
        {
            for (Visual? v = from; v != null; v = v.GetVisualParent())
            {
                if (v is Control c && GetName(c) is { Length: > 0 })
                {
                    return c;
                }
            }
            return null;
        }
    }
}
