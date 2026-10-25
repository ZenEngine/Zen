using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Xunit;
using ZenEditor.App.Details;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// MeshComponent の詳細パネル customization: 上書きマテリアルを「メッシュの slot 1 個 = 1 行」で
    /// 見せ、行をそのまま配列の同 index へ結びつける。
    ///  - slot 名で行が並び、汎用の配列行は消える
    ///  - 配列より後ろの slot に書くと必要な長さまで伸びる(前を空で埋める)
    ///  - 空に戻すと末尾の空上書きは残さない
    ///  - slot 構成が分からない(メッシュ未設定)ときは触らない = 汎用の配列行のまま
    /// </summary>
    public sealed class MeshComponentDetailsTests
    {
        private static readonly AssetTypeId MeshWireId = AssetTypeId.Hash("Zen.StaticMesh");     // StaticMeshAsset の wire ID
        private static readonly AssetTypeId MaterialWireId = new AssetTypeId(0x4C54414D); // 任意(マテリアル参照の型制約としてだけ使う)

        // ===== 代役サービス =====

        private sealed class FakeAssetManager : IAssetManager
        {
            private readonly Dictionary<AssetId, Asset> _assets = new();

            public bool IsDirty(AssetId id) => false;
            public IReadOnlyCollection<AssetId> DirtyAssets => Array.Empty<AssetId>();
            public void MarkDirty(AssetId id) { }
            public void ClearDirty(AssetId id) { }
            // 代役では発火しない(購読は捨てる)。自前 add/remove で「未使用イベント」警告も出さない。
            public event Action<AssetDirtyChanged>? DirtyChanged { add { } remove { } }
            public event Action<AssetId>? Saved { add { } remove { } }

            public Task<AssetHandle<T>> LoadAssetAsync<T>(
                AssetId id, CancellationToken cancellationToken = default) where T : Asset =>
                Task.FromResult(_assets.TryGetValue(id, out Asset? a) && a is T
                    ? new AssetHandle<T>(id) : default);

            public Task SaveAsync(Asset assetToSave) => Task.CompletedTask;
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public System.Threading.Tasks.Task ReplaceAsync(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();

            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset
            {
                asset.SetAssetId(id);
                _assets[id] = asset;
                return new AssetHandle<T>(id);
            }

            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset
            {
                if (_assets.TryGetValue(handle.Id, out Asset? a) && a is T typed)
                {
                    asset = typed;
                    return true;
                }
                asset = null!;
                return false;
            }

            public T Get<T>(AssetHandle<T> handle) where T : Asset =>
                TryGet(handle, out T a) ? a : throw new KeyNotFoundException();

            public bool TryGetUntyped(AssetHandle handle, out Asset asset) =>
                _assets.TryGetValue(handle.Id, out asset!);
        }

        private sealed class FakeRegistry : IAssetRegistry
        {
            private readonly Dictionary<AssetId, AssetRecord> _records = new();

            public void Add(AssetRecord record) => _records[record.AssetId] = record;
            public IEnumerable<AssetRecord> Enumerate() => _records.Values;

            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = _records.Values.FirstOrDefault(r => r.Path == virtualPath);
                return record.AssetId.IsValid;
            }

            public bool TryGetAsset(AssetId id, out AssetRecord record) => _records.TryGetValue(id, out record);
        }

        private sealed class FakeTypes : IAssetTypeRegistry
        {
            public void RegisterType(AssetTypeDescriptor descriptor) { }
            public bool TryGetType(Type type, out AssetTypeDescriptor descriptor) { descriptor = null!; return false; }
            public bool TryGetTypeByWireId(AssetTypeId wireId, out Type? type)
            {
                type = wireId == MeshWireId ? typeof(StaticMeshAsset) : null;
                return type != null;
            }
            public IReadOnlyCollection<AssetTypeDescriptor> Types => Array.Empty<AssetTypeDescriptor>();
            public IEnumerable<AssetTypeDescriptor> CreatableTypes => Array.Empty<AssetTypeDescriptor>();
        }

        /// <summary>アセット参照として編集子が作れることだけを代役で満たす(中身は見ない)。</summary>
        private sealed class RefEditors : IPropertyEditorRegistry
        {
            public Control? Create(PropertyHandle handle) =>
                handle.Desc.Type.IsResourceRef ? new Control() : null;
        }

        // ===== 道具 =====

        private static TypeRegistry Schema() => new("mesh-test", new ZnType[]
        {
            new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                Fields = new[]
                {
                    new Property { Name = "_mesh", Type = ZnTypeRef.ResourceRef(MeshWireId) },
                    new Property
                    {
                        Name = "_overrideMaterials",
                        Type = ZnTypeRef.Array(ZnTypeRef.ResourceRef(MaterialWireId)),
                    },
                },
            },
        });

        /// <summary>
        /// slot 名を持つメッシュを登録し、そのメッシュを差したコンポーネントのレイアウトを組む。
        /// 各 slot にはメッシュ側の既定マテリアルを 1 個ずつ割り当てて返す(未上書き表示の検証用)。
        /// </summary>
        private static (List<DetailRow> Rows, StructValue Doc, List<AssetId> Defaults) Build(
            params string[] slotNames) => Build(null, slotNames);

        /// <summary><paramref name="onRebuild"/> はレイアウトの再構築要求(RequestRebuild)を数えるため。</summary>
        private static (List<DetailRow> Rows, StructValue Doc, List<AssetId> Defaults) Build(
            Action? onRebuild, string[] slotNames)
        {
            var assets = new FakeAssetManager();
            var registry = new FakeRegistry();
            AssetId meshId = AssetId.New();
            var defaults = new List<AssetId>();
            if (slotNames.Length > 0)
            {
                foreach (string _ in slotNames)
                {
                    defaults.Add(AssetId.New());
                }
                var mesh = new StaticMeshAsset
                {
                    Materials = slotNames
                        .Select((n, i) => new StaticMaterialSlot
                        {
                            ImportedName = n,
                            Material = (HardAssetId<ZenEditor.Material.MaterialAsset>)defaults[i],
                        })
                        .ToList(),
                };
                assets.Register(meshId, mesh);
                registry.Add(new AssetRecord("/Game/Meshes/M.znasset", meshId, MeshWireId));
            }

            TypeRegistry schema = Schema();
            ZnClass cls = schema.FindClass("StaticMeshComponent")!;
            StructValue doc = DefaultValues.ForClass(schema, cls);
            doc.Fields["_mesh"] = new ScalarValue(
                slotNames.Length > 0 ? meshId.ToString() : string.Empty);

            var ctx = new DetailRowContext
            {
                Registry = schema,
                Editors = new RefEditors(),
                RequestRebuild = _ => onRebuild?.Invoke(),
            };
            var targets = new IPropertyTarget[] { new DocumentTarget(doc) };
            var builder = new DetailLayoutBuilder(ctx, new[] { cls }, schema.GetAllFields(cls), targets);
            var cache = new MeshMaterialSlotCache(assets, registry, new FakeTypes(), null);
            new MeshComponentDetails(new RefEditors(), cache, registry).CustomizeDetails(builder);
            return (DetailRowBuilder.Build(ctx, builder.Freeze()), doc, defaults);
        }

        private static IReadOnlyList<DetailRow> SlotRows(List<DetailRow> rows) =>
            rows.First(r => r.Header == "Materials").Children;

        private static ArrayValue Overrides(StructValue doc) => (ArrayValue)doc.Fields["_overrideMaterials"];

        // ===== slot 行 =====

        [Fact]
        public void SlotRows_UseMeshSlotNames_AndReplaceTheArrayRow()
        {
            var (rows, _, _) = Build("Body", string.Empty, "Glass");

            Assert.Equal(
                new[] { "Body", "Element 1", "Glass" },
                SlotRows(rows).Select(r => r.Header));
            // 汎用の配列行はどのカテゴリにも残らない(編集面は slot 行だけ)。
            Assert.DoesNotContain(
                rows.SelectMany(c => c.Children),
                r => r.Handle?.Desc.Name == "_overrideMaterials");
        }

        [Fact]
        public void SlotRows_ShowTheMeshDefault_WhenNothingIsOverridden()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");

            Assert.Empty(Overrides(doc).Items); // 上書きは 1 つも無い
            // それでも全 slot が並び、欄には実際に描かれるマテリアル(メッシュ既定)が出る。
            Assert.Equal(
                defaults.Select(d => d.ToString()),
                SlotRows(rows).Select(r => r.Handle!.GetString()));
        }

        [Fact]
        public void OverriddenSlot_ShowsTheOverride_NotTheMeshDefault()
        {
            var (rows, _, defaults) = Build("Body", "Glass");
            AssetId glass = AssetId.New();

            SlotRows(rows)[1].Handle!.SetString(glass.ToString());

            Assert.Equal(defaults[0].ToString(), SlotRows(rows)[0].Handle!.GetString());
            Assert.Equal(glass.ToString(), SlotRows(rows)[1].Handle!.GetString());
        }

        [Fact]
        public void PickingTheMeshDefault_DoesNotRecordAnOverride()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");

            SlotRows(rows)[1].Handle!.SetString(defaults[1].ToString());

            Assert.Empty(Overrides(doc).Items); // 表示は同じまま = 差分を作らない
        }

        // ===== 書き込み =====

        [Fact]
        public void WritingLaterSlot_GrowsArray_AndPadsEarlierSlots()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");
            AssetId material = AssetId.New();

            SlotRows(rows)[1].Handle!.SetString(material.ToString());

            ArrayValue items = Overrides(doc);
            Assert.Equal(2, items.Items.Count);
            Assert.Equal(string.Empty, ((ScalarValue)items.Items[0]).AsString());
            Assert.Equal(material.ToString(), ((ScalarValue)items.Items[1]).AsString());
        }

        [Fact]
        public void ClearingTheLastSlot_DropsTrailingEmptyOverrides()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");
            SlotRows(rows)[1].Handle!.SetString(AssetId.New().ToString());

            SlotRows(rows)[1].Handle!.SetString(string.Empty);

            Assert.Empty(Overrides(doc).Items);
        }

        [Fact]
        public void PickingTheMeshDefault_OnAnOverriddenSlot_RemovesTheOverride()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");
            SlotRows(rows)[1].Handle!.SetString(AssetId.New().ToString());

            SlotRows(rows)[1].Handle!.SetString(defaults[1].ToString());

            Assert.Empty(Overrides(doc).Items); // メッシュ既定と同じ = 上書きを持たない状態へ戻る
        }

        [Fact]
        public void WritingEarlierSlot_KeepsLaterOverride()
        {
            var (rows, doc, defaults) = Build("Body", "Glass");
            AssetId glass = AssetId.New();
            AssetId body = AssetId.New();
            SlotRows(rows)[1].Handle!.SetString(glass.ToString());

            SlotRows(rows)[0].Handle!.SetString(body.ToString());

            ArrayValue items = Overrides(doc);
            Assert.Equal(
                new[] { body.ToString(), glass.ToString() },
                items.Items.Select(i => ((ScalarValue)i).AsString()));
        }

        // ===== メッシュ差し替え =====

        private static PropertyHandle MeshHandle(List<DetailRow> rows) =>
            rows.SelectMany(c => c.Children).First(r => r.Handle?.Desc.Name == "_mesh").Handle!;

        [Fact]
        public void ChangingTheMesh_RequestsARebuild_SoSlotRowsFollowTheNewMesh()
        {
            int rebuilds = 0;
            var (rows, _, _) = Build(() => rebuilds++, new[] { "Body", "Glass" });

            MeshHandle(rows).SetString(AssetId.New().ToString());

            Assert.Equal(1, rebuilds); // 差し替え 1 回 = 再構築 1 回(slot 行は組み直しで新メッシュに追従)
        }

        [Fact]
        public void ExternalMeshChange_AlsoRequestsARebuild()
        {
            int rebuilds = 0;
            var (rows, doc, _) = Build(() => rebuilds++, new[] { "Body", "Glass" });

            doc.Fields["_mesh"] = new ScalarValue(AssetId.New().ToString()); // Undo/外部変更を模す
            MeshHandle(rows).NotifyExternalChanged();

            Assert.Equal(1, rebuilds);
        }

        /// <summary>
        /// 外からの「読み直して」(RefreshValues は値が同じ行にも全部配る)でメッシュが変わっていなければ作り直さない。
        /// ギズモのドラッグは Transform の Live を 30Hz で配るので、ここで作り直すと詳細パネル全体の再構築が毎回走り、
        /// UI スレッドが詰まって値が数秒遅れで追いつく + 非常に重い、になっていた。
        /// </summary>
        [Fact]
        public void ExternalNotifyWithTheSameMesh_DoesNotRebuild()
        {
            int rebuilds = 0;
            var (rows, _, _) = Build(() => rebuilds++, new[] { "Body", "Glass" });

            for (int i = 0; i < 30; i++)
            {
                MeshHandle(rows).NotifyExternalChanged(); // 他のコンポーネント(Transform 等)の値の変化で届く読み直し
            }

            Assert.Equal(0, rebuilds);
        }

        [Fact]
        public void EditingAMaterialSlot_DoesNotRebuildTheLayout()
        {
            int rebuilds = 0;
            var (rows, _, _) = Build(() => rebuilds++, new[] { "Body", "Glass" });

            SlotRows(rows)[1].Handle!.SetString(AssetId.New().ToString());

            Assert.Equal(0, rebuilds); // slot の上書きは行を作り直さない(メッシュ購読が誤発火しない)
        }

        // ===== 退避路 =====

        [Fact]
        public void WithoutAMesh_TheGenericArrayRowIsKept()
        {
            var (rows, _, _) = Build(); // メッシュ未設定 = slot 数が決まらない

            Assert.DoesNotContain(rows, r => r.Header == "Materials");
            Assert.Contains(
                rows.SelectMany(c => c.Children),
                r => r.Handle?.Desc.Name == "_overrideMaterials");
        }
    }
}
