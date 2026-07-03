using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>
    /// テクスチャノードの Texture(AssetId 参照)プロパティが DetailPanel で
    /// 「アセットピッカー(Button)」として出る回帰テスト。以前は生 GUID 文字列の TextBox になっていた。
    /// </summary>
    public class AssetReferenceEditorTests
    {
        [AvaloniaFact]
        public void TextureProperty_RendersAsPickerButton_NotRawText()
        {
            // 実アプリでは CoreModule が登録する型アダプタ。テストでは明示登録(冪等)。
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());

            var node = new TextureSampleNode();
            ConfigSchema schema = ConfigReflector.BuildSchema(node.GetType());

            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(new AssetReferencePropertyEditor(registry: null, types: null).Create); // 未注入でも "None" 表示

            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(node));

            DetailRow textureRow = FindRow(vm, "Texture");
            Assert.NotNull(textureRow.Editor);
            var button = Assert.IsType<Button>(textureRow.Editor); // 生テキストでなくピッカー
            var label = Assert.IsType<TextBlock>(button.Content);
            Assert.Equal("None", label.Text);                     // 空参照は "None"(生 GUID でない)
        }

        private static DetailRow FindRow(DetailPanelViewModel vm, string header)
        {
            foreach (DetailRow cat in vm.Rows)
            {
                DetailRow? hit = Find(cat, header);
                if (hit != null)
                {
                    return hit;
                }
            }
            Assert.Fail($"row '{header}' not found");
            return null!;
        }

        private static DetailRow? Find(DetailRow row, string header)
        {
            if (row.Kind == DetailRowKind.Property && row.Header == header)
            {
                return row;
            }
            foreach (DetailRow child in row.Children)
            {
                DetailRow? hit = Find(child, header);
                if (hit != null)
                {
                    return hit;
                }
            }
            return null;
        }
    }
}
