using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Material;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>
    /// アセットピッカーの型フィルタ回帰テスト。
    /// - <c>AssetId&lt;T&gt;</c> の T が Core 以外のアセンブリ(MaterialAsset=ZenEditor.Material)でも
    ///   <see cref="IAssetTypeRegistry"/> 経由で解決され、他型(テクスチャ)が候補に混ざらないこと。
    ///   (旧実装は Core アセンブリしか探さず解決失敗 → 黙って全アセット表示=fail-open だった。)
    /// - 型指定があるのに解決できない参照は候補ゼロ(fail-closed)であること。
    /// </summary>
    public class AssetPickerTypeFilterTests
    {
        private static readonly AssetTypeId MaterialWireId = AssetTypeId.Hash("Zen.Material"); // 'MATL'
        private static readonly AssetTypeId TextureWireId = AssetTypeId.Hash("Zen.Texture2D");  // 'TEX2'

        private sealed class FakeAssetRegistry : IAssetRegistry
        {
            public List<AssetRecord> Records { get; } = new();

            public IEnumerable<AssetRecord> Enumerate() => Records;

            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.Path == virtualPath);
                return record.Path != null;
            }

            public bool TryGetAsset(AssetId id, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.AssetId == id);
                return record.Path != null;
            }
        }

        private static AssetTypeRegistry BuildTypes()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextureAsset), DisplayName = "Texture" });
            return types;
        }

        private static FakeAssetRegistry BuildRegistry()
        {
            var registry = new FakeAssetRegistry();
            registry.Records.Add(new AssetRecord("/Game/M_Wall.znasset", AssetId.New(), MaterialWireId));
            registry.Records.Add(new AssetRecord("/Game/T_Wall.znasset", AssetId.New(), TextureWireId));
            return registry;
        }

        // TextureSampleNode.Texture(HardAssetId<Texture2DAsset>)のピッカーを開き、候補名を返す。
        private static IReadOnlyList<string> OpenAndListCandidates(
            AssetReferencePropertyEditor editor, object node, string rowHeader)
        {
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());
            ConfigSchema schema = ConfigReflector.BuildSchema(node.GetType());
            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(editor.Create);
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new ZenEditor.Core.Services.SelectionService(), editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(node));

            DetailRow row = FindRow(vm, rowHeader);
            Control editorControl = row.Editor!;
            // 参照ウィジェット = Grid[大サムネ Border, 右 StackPanel]。右側の先頭がドロップダウン。
            var right = (StackPanel)((Grid)editorControl).Children[1];
            var button = (Button)right.Children[0];
            button.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));

            var flyout = (Avalonia.Controls.Flyout)button.Flyout!;
            var panel = (StackPanel)flyout.Content!;
            var list = panel.Children.OfType<ListBox>().Single();
            return ((IEnumerable<object>)list.ItemsSource!)
                .Select(i => (string)i.GetType().GetProperty("Name")!.GetValue(i)!)
                .ToList();
        }

        [AvaloniaFact]
        public void TypedReference_CrossAssemblyType_FiltersToAssignableOnly()
        {
            // MaterialSlot.Material 相当: HardAssetId<MaterialAsset>(ZenEditor.Material アセンブリの型)。
            var editor = new AssetReferencePropertyEditor(BuildRegistry(), BuildTypes(), navigator: null, thumbnails: null,
                thumbnailGeneration: null, assetEditors: null, log: null);
            IReadOnlyList<string> names = OpenAndListCandidates(editor, new MaterialSlotHolder(), "Material");

            Assert.Contains("M_Wall", names);
            Assert.DoesNotContain("T_Wall", names); // テクスチャは Material 欄に出ない
        }

        [AvaloniaFact]
        public void TypedReference_UnresolvableType_ShowsNoCandidates()
        {
            // 型レジストリが空 = FullName を解決できない。任意型へ落とさず候補ゼロ(fail-closed)。
            var editor = new AssetReferencePropertyEditor(
                BuildRegistry(), new AssetTypeRegistry(), navigator: null, thumbnails: null,
                thumbnailGeneration: null, assetEditors: null, log: null);
            IReadOnlyList<string> names = OpenAndListCandidates(editor, new MaterialSlotHolder(), "Material");

            Assert.Single(names); // "(None)" のみ
            Assert.Equal("(None)", names[0]);
        }

        /// <summary>StaticMaterialSlot.Material と同形のテスト用ホルダ。</summary>
        private sealed class MaterialSlotHolder
        {
            public HardAssetId<MaterialAsset> Material { get; set; }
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
