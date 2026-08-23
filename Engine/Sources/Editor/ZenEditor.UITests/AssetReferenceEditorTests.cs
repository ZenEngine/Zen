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
            // サービス null はテストの明示選択(production は composition root の DI singleton が必ず供給)。
            editors.RegisterEditor(new AssetReferencePropertyEditor(
                registry: null, types: null, navigator: null, thumbnails: null,
                assetEditors: null, log: null).Create); // 未注入でも "None" 表示

            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(node));

            DetailRow textureRow = FindRow(vm, "Texture");
            Assert.NotNull(textureRow.Editor);
            // 参照ウィジェット = 左に大サムネ(Border)、右にドロップダウン+小ボタン列。生テキストでない。
            var root = Assert.IsType<Grid>(textureRow.Editor);
            var preview = Assert.IsType<Border>(root.Children[0]);
            var previewPanel = Assert.IsType<Panel>(preview.Child);
            var glyph = Assert.IsType<TextBlock>(previewPanel.Children[0]);
            var thumb = Assert.IsType<Avalonia.Controls.Image>(previewPanel.Children[1]);
            var right = Assert.IsType<StackPanel>(root.Children[1]);
            var button = Assert.IsType<Button>(right.Children[0]); // ピッカー(ドロップダウン)
            var value = Assert.IsType<DockPanel>(button.Content);
            var label = Assert.IsType<TextBlock>(value.Children[1]); // [0]=シェブロン(Dock.Right)
            Assert.False(thumb.IsVisible);    // 空参照は絵無し
            Assert.False(glyph.IsVisible);
            Assert.Equal("None", label.Text); // 空参照は "None"(生 GUID でない)
            Assert.Single(right.Children);    // navigator 無し(テスト)では小ボタン列は出ない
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
