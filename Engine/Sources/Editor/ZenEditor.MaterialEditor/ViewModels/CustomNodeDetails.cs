using System.Collections.Generic;
using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// Custom ノードの詳細パネル customization(UE の IDetailCustomization 相当・マテリアルエディタが所有)。
    /// <c>Code</c>(Slang コード)は基盤の string 編集子(1 行 TextBox・高さ 22px)では書けないため、
    /// 既定行を隠して等幅・複数行のエディタ行に差し替える。確定は LostFocus(基盤の TextEditor と同じ規約)。
    /// <para>
    /// DetailPanel 側の編集子レジストリ(<see cref="IPropertyEditorRegistry"/>)は共有の 1 個だけで、
    /// 用途特化の編集はここのようにクラス Id(<see cref="CustomNode"/>)に紐づく customization で表す —
    /// 「プロパティ名 Code の string」という規約はこのクラスの中にしか効かず、他のエディタへ漏れない。
    /// </para>
    /// </summary>
    internal sealed class CustomNodeDetails : IDetailCustomization
    {
        private const string CodeProperty = "Code";

        public void CustomizeDetails(IDetailLayoutBuilder builder)
        {
            PropertyHandle? code = builder.GetProperty(CodeProperty);
            if (code == null || code.Desc.Type.Kind != TypeKind.String)
            {
                return; // スキーマに Code が無い/型が違う(将来のリネーム等)なら既定行のまま
            }
            builder.HideProperty(CodeProperty);

            var textBox = new TextBox
            {
                Text = code.GetString(),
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
                    code.SetString(textBox.Text ?? string.Empty);
                    edited = false;
                }
            };
            // 外部変更(Undo 等)の再読込。入力中(フォーカス保持)は触らない。
            code.ExternalChanged += () =>
            {
                if (!textBox.IsFocused)
                {
                    textBox.Text = code.GetString();
                    edited = false;
                }
            };

            // 既定行と同じ位置(宣言順)に置く。Code は [Category] 未指定 = "General" に落ちる。
            builder.EditCategory(string.IsNullOrEmpty(code.Desc.Category) ? "General" : code.Desc.Category)
                .AddCustomRow(CodeProperty)
                .NameText(code.Desc.DisplayName ?? CodeProperty)
                .FilterString("code")
                .SortOrder(DeclarationIndex(builder.Properties, CodeProperty))
                .BoundTo(code)
                .ValueContent(textBox);
        }

        private static int DeclarationIndex(IReadOnlyList<Property> properties, string name)
        {
            for (int i = 0; i < properties.Count; i++)
            {
                if (properties[i].Name == name)
                {
                    return i;
                }
            }
            return int.MaxValue;
        }
    }

    /// <summary><see cref="CustomNode"/> への登録宣言(<see cref="Integration.MaterialEditorModule"/> が DI へ入れる)。</summary>
    internal sealed class CustomNodeDetailsRegistration : IDetailCustomizationRegistration
    {
        public TypeId ClassId => ConfigReflector.TypeIdOf(typeof(CustomNode));

        public IDetailCustomization Create() => new CustomNodeDetails();
    }
}
