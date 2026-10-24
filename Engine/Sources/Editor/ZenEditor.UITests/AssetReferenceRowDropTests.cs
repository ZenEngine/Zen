using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Material;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>
    /// アセット参照ウィジェット(値側の矩形 = サムネ+名前+操作ボタン)へのドロップ。編集子はルート
    /// Control に <see cref="RowDropTarget"/> ハンドラを付け、自身の DragOver/Drop から呼ぶ。
    /// ここではその契約(型制約・適用・非アセットドラッグ無視)と、受け口がウィジェットのルートで
    /// あること(AllowDrop)を検証する。
    /// </summary>
    public class AssetReferenceRowDropTests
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

        private sealed class MaterialSlotHolder
        {
            public HardAssetId<MaterialAsset> Material { get; set; }
        }

        private static DataObject Payload(params (AssetId Id, AssetTypeId TypeId)[] assets)
        {
            var data = new DataObject();
            data.Set(AssetDragPayload.Format, AssetDragPayload.Encode(assets));
            return data;
        }

        [AvaloniaFact]
        public void RowHandler_AcceptsMatchingTypeAndAppliesReference()
        {
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());
            var registry = new FakeAssetRegistry();
            var material = new AssetRecord("/Game/M_Wall.znasset", AssetId.New(), MaterialWireId);
            var texture = new AssetRecord("/Game/T_Wall.znasset", AssetId.New(), TextureWireId);
            registry.Records.Add(material);
            registry.Records.Add(texture);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextureAsset), DisplayName = "Texture" });

            var holder = new MaterialSlotHolder();
            ConfigSchema schema = ConfigReflector.BuildSchema(holder.GetType());
            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(new AssetReferencePropertyEditor(registry, types, navigator: null,
                thumbnails: null, thumbnailGeneration: null, assetEditors: null, log: null).Create);
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(holder));

            DetailRow row = vm.Rows.SelectMany(Flatten).First(r => r.Kind == DetailRowKind.Property && r.Header == "Material"); // Rows は平坦化済み+Children 併載なので First
            Control widget = row.Editor!;
            Assert.True(DragDrop.GetAllowDrop(widget)); // 受け口 = ウィジェット全体(サムネ+名前+ボタンの矩形)
            IRowDropHandler? handler = RowDropTarget.GetHandler(widget);
            Assert.NotNull(handler);

            // 型不一致(Texture → Material 参照)は「置けない」+ 適用なし(ただしアセットドラッグは消費)。
            Assert.Equal(DragDropEffects.None, handler!.Query(Payload((texture.AssetId, TextureWireId))));
            Assert.True(handler.Drop(Payload((texture.AssetId, TextureWireId))));
            Assert.False(holder.Material.IsValid);

            // 型一致は Copy + 参照が書き換わる。
            Assert.Equal(DragDropEffects.Copy, handler.Query(Payload((material.AssetId, MaterialWireId))));
            Assert.True(handler.Drop(Payload((material.AssetId, MaterialWireId))));
            Assert.Equal(material.AssetId, holder.Material.Value);

            // アセット以外のドラッグ(行の並べ替え等)には触らない。
            var other = new DataObject();
            other.Set("zen.detailrow", row);
            Assert.Equal(DragDropEffects.None, handler.Query(other));
            Assert.False(handler.Drop(other));
        }

        private static IEnumerable<DetailRow> Flatten(DetailRow row)
        {
            yield return row;
            foreach (DetailRow child in row.Children)
            {
                foreach (DetailRow r in Flatten(child))
                {
                    yield return r;
                }
            }
        }
    }
}
