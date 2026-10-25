using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Xunit;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.PropertyMatrix;
using ZenEditor.Reflection;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    /// <summary>
    /// プロパティマトリクス: スキーマ結合(異種型の共通フィールド)・行/列の構築・ピン留めによる列の作り直し・
    /// 行フィルタ・行選択→詳細パネルの N 対象編集(dirty/Undo/保存)・コンテンツブラウザのコマンド登録を検証する。
    /// </summary>
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public class PropertyMatrixTests
    {
        // ---- テスト用アセット型(INPC 無しの素朴なプロパティ = MarkDirty の明示経路を検証する) ----

        private sealed class WidgetAsset : Asset
        {
            public string Label { get; set; } = "w";
            public int Count { get; set; } = 1;
            public float Scale { get; set; } = 1f;
            public bool Enabled { get; set; } = true;
            public List<int> Tags { get; set; } = new();
        }

        private sealed class GadgetAsset : Asset
        {
            public string Label { get; set; } = "g";
            public string Count { get; set; } = "not-an-int"; // 同名だが型違い = 共通フィールドから外れる
            public float Scale { get; set; } = 2f;
            public bool Enabled { get; set; }
        }

        // ---- 代役サービス ----

        private sealed class FakeAssetManager : IAssetManager
        {
            private readonly Dictionary<AssetId, Asset> _assets = new();
            private readonly HashSet<AssetId> _dirty = new();

            public List<Asset> SavedAssets { get; } = new();

            public bool IsDirty(AssetId id) => _dirty.Contains(id);
            public IReadOnlyCollection<AssetId> DirtyAssets => _dirty;

            public void MarkDirty(AssetId id)
            {
                if (id.IsValid && _dirty.Add(id))
                {
                    DirtyChanged?.Invoke(new AssetDirtyChanged(id, true));
                }
            }

            public void ClearDirty(AssetId id)
            {
                if (_dirty.Remove(id))
                {
                    DirtyChanged?.Invoke(new AssetDirtyChanged(id, false));
                }
            }

            public event Action<AssetDirtyChanged>? DirtyChanged;

            public Task<AssetHandle<T>> LoadAssetAsync<T>(AssetId id, CancellationToken cancellationToken = default) where T : Asset =>
                Task.FromResult(_assets.TryGetValue(id, out Asset? a) && a is T ? new AssetHandle<T>(id) : default);

            public Task SaveAsync(Asset assetToSave)
            {
                SavedAssets.Add(assetToSave);
                ClearDirty(assetToSave.AssetId);
                return Task.CompletedTask;
            }

            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public System.Threading.Tasks.Task ReplaceAsync(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();
            public event Action<AssetId>? Saved { add { } remove { } }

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

            public T Get<T>(AssetHandle<T> handle) where T : Asset => TryGet(handle, out T a) ? a : throw new KeyNotFoundException();

            public bool TryGetUntyped(AssetHandle handle, out Asset asset) => _assets.TryGetValue(handle.Id, out asset!);
        }

        private sealed class FakeTypes : IAssetTypeRegistry
        {
            public void RegisterType(AssetTypeDescriptor descriptor) { }
            public bool TryGetType(Type type, out AssetTypeDescriptor descriptor) { descriptor = null!; return false; }
            public bool TryGetTypeByWireId(AssetTypeId wireId, out Type? type) { type = null; return false; }
            public IReadOnlyCollection<AssetTypeDescriptor> Types => Array.Empty<AssetTypeDescriptor>();
            public IEnumerable<AssetTypeDescriptor> CreatableTypes => Array.Empty<AssetTypeDescriptor>();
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

        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Control? Create(PropertyHandle handle) => null;
        }

        private static AssetId NewId() => AssetId.New();

        private static (PropertyMatrixViewModel vm, FakeAssetManager assets, FakeRegistry registry, List<LoadedAsset> loaded) Build(params Asset[] assets)
        {
            var manager = new FakeAssetManager();
            var registry = new FakeRegistry();
            var loaded = new List<LoadedAsset>();
            int i = 0;
            foreach (Asset asset in assets)
            {
                AssetId id = NewId();
                string path = $"/Game/Things/{asset.GetType().Name}_{i++}.znasset";
                manager.Register(id, asset);
                registry.Add(new AssetRecord(path, id, new AssetTypeId(1)));
                loaded.Add(new LoadedAsset(id, path, asset));
            }
            var vm = new PropertyMatrixViewModel(manager, new FakeTypes(), registry, new NullEditors());
            return (vm, manager, registry, loaded);
        }

        private static int PinnedCount(PropertyMatrixViewModel vm) => vm.ColumnOptions.Count(o => o.IsPinned);

        // 固定列 = Name / Type / Path。
        private const int FixedColumns = 3;

        // ===== スキーマ結合 =====

        [Fact]
        public void Schema_CommonFields_IntersectByNameAndType()
        {
            PropertyMatrixSchema schema = PropertyMatrixSchema.Build(new[] { typeof(WidgetAsset), typeof(GadgetAsset) });

            string[] names = schema.CommonFields.Select(f => f.Name).ToArray();
            Assert.Equal(new[] { "Label", "Scale", "Enabled" }, names); // Count は型違い、Tags は片側のみ
            Assert.NotNull(schema.Registry.FindClass(schema.ClassOf(typeof(WidgetAsset)).Id));
            Assert.NotNull(schema.Registry.FindClass(schema.ClassOf(typeof(GadgetAsset)).Id));
        }

        [Fact]
        public void Schema_SingleType_KeepsAllFields_ButArraysAreNotColumns()
        {
            PropertyMatrixSchema schema = PropertyMatrixSchema.Build(new[] { typeof(WidgetAsset) });

            Assert.Contains(schema.CommonFields, f => f.Name == "Tags");
            Property tags = schema.CommonFields.First(f => f.Name == "Tags");
            Assert.False(PropertyMatrixSchema.IsColumnCandidate(tags));
            Assert.True(PropertyMatrixSchema.IsColumnCandidate(schema.CommonFields.First(f => f.Name == "Scale")));
        }

        // ===== 行 / 列 =====

        [Fact]
        public void SetAssets_BuildsRows_ColumnOptions_AndSource()
        {
            var (vm, _, _, loaded) = Build(new WidgetAsset(), new WidgetAsset(), new GadgetAsset());
            vm.SetAssets(loaded);

            Assert.Equal(3, vm.Rows.Count);
            Assert.Equal("Property Matrix (3)", vm.Title);
            Assert.Equal(new[] { "Label", "Scale", "Enabled" }, vm.ColumnOptions.Select(o => o.Property.Name));
            Assert.Equal(3, PinnedCount(vm)); // 候補 3 個は既定上限(6)以下なので全部ピン留め
            Assert.NotNull(vm.Source);
            Assert.Equal(FixedColumns + 3, vm.Source!.Columns.Count);
            Assert.NotNull(vm.Details);
        }

        [Fact]
        public void TogglingPin_RebuildsSourceColumns()
        {
            var (vm, _, _, loaded) = Build(new WidgetAsset(), new WidgetAsset());
            vm.SetAssets(loaded);
            var before = vm.Source;
            int pinned = PinnedCount(vm);

            vm.ColumnOptions.First(o => o.Property.Name == "Scale").IsPinned = false;

            Assert.NotSame(before, vm.Source);
            Assert.Equal(FixedColumns + pinned - 1, vm.Source!.Columns.Count);

            vm.UnpinAllColumnsCommand.Execute(null);
            Assert.Equal(FixedColumns, vm.Source!.Columns.Count);

            vm.PinAllColumnsCommand.Execute(null);
            Assert.Equal(FixedColumns + vm.ColumnOptions.Count, vm.Source!.Columns.Count);
        }

        [Fact]
        public void SearchText_FiltersRows_ByNamePathOrType()
        {
            var (vm, _, _, loaded) = Build(new WidgetAsset(), new GadgetAsset());
            vm.SetAssets(loaded);

            vm.SearchText = "gadget";
            Assert.Single(vm.Rows);
            Assert.Equal("GadgetAsset_1", vm.Rows[0].Name);

            vm.SearchText = string.Empty;
            Assert.Equal(2, vm.Rows.Count);
        }

        // ===== 選択 → 詳細パネル(N 対象一括編集) =====

        [Fact]
        public void SelectingRows_FeedsDetails_AndEditWritesAllSelected_AndMarksDirty()
        {
            var a = new WidgetAsset { Scale = 1f };
            var b = new WidgetAsset { Scale = 2f };
            var c = new WidgetAsset { Scale = 3f };
            var (vm, assets, _, loaded) = Build(a, b, c);
            vm.SetAssets(loaded);

            var selection = vm.Source!.RowSelection!;
            selection.Select(new IndexPath(0));
            selection.Select(new IndexPath(1));

            Assert.Equal(2, vm.SelectedRows.Count);
            Assert.Equal("2 objects", vm.Details!.ObjectTitle);

            // 詳細パネルの Scale 行は 2 対象を束ねる(値が割れている)。
            DetailRow scaleRow = vm.Details.Rows.First(r => r.Handle?.Desc.Name == "Scale");
            Assert.Equal(2, scaleRow.Handle!.TargetCount);
            Assert.True(scaleRow.Handle.HasMultipleValues());

            scaleRow.Handle.SetDouble(5.0);

            Assert.Equal(5f, a.Scale);
            Assert.Equal(5f, b.Scale);
            Assert.Equal(3f, c.Scale); // 非選択は無傷
            Assert.True(assets.IsDirty(loaded[0].Id));
            Assert.True(assets.IsDirty(loaded[1].Id));
            Assert.False(assets.IsDirty(loaded[2].Id));
            Assert.True(vm.Rows[0].IsDirty);
            Assert.Equal(2, vm.DirtyCount);
            Assert.False(scaleRow.Handle.HasMultipleValues());
        }

        [Fact]
        public void Undo_RevertsBulkEdit_PerTarget()
        {
            var a = new WidgetAsset { Count = 1 };
            var b = new WidgetAsset { Count = 2 };
            var (vm, _, _, loaded) = Build(a, b);
            vm.SetAssets(loaded);
            var selection = vm.Source!.RowSelection!;
            selection.Select(new IndexPath(0));
            selection.Select(new IndexPath(1));

            DetailRow row = vm.Details!.Rows.First(r => r.Handle?.Desc.Name == "Count");
            row.Handle!.SetInt(9);
            Assert.Equal(9, a.Count);
            Assert.Equal(9, b.Count);
            Assert.True(vm.UndoEditCommand.CanExecute(null));

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(1, a.Count);
            Assert.Equal(2, b.Count); // 対象ごとの元値へ戻る

            vm.RedoEditCommand.Execute(null);
            Assert.Equal(9, a.Count);
            Assert.Equal(9, b.Count);
        }

        [Fact]
        public async Task SaveAll_SavesOnlyDirty_AndClearsMarks()
        {
            var a = new WidgetAsset();
            var b = new WidgetAsset();
            var (vm, assets, _, loaded) = Build(a, b);
            vm.SetAssets(loaded);
            Assert.False(vm.SaveAllCommand.CanExecute(null));

            vm.Source!.RowSelection!.Select(new IndexPath(1));
            DetailRow row = vm.Details!.Rows.First(r => r.Handle?.Desc.Name == "Label");
            row.Handle!.SetString("renamed");
            Assert.True(vm.SaveAllCommand.CanExecute(null));

            await vm.SaveAllCommand.ExecuteAsync(null);

            Assert.Equal(new Asset[] { b }, assets.SavedAssets);
            Assert.Equal(0, vm.DirtyCount);
            Assert.False(vm.Rows[1].IsDirty);
        }

        [Fact]
        public async Task LoadAsync_SkipsUnknownIds_AndLoadsTheRest()
        {
            var (vm, _, _, loaded) = Build(new WidgetAsset(), new GadgetAsset());

            await vm.LoadAsync(new[] { loaded[0].Id, NewId(), loaded[1].Id });

            Assert.Equal(2, vm.Rows.Count);
            Assert.Contains("1 could not be loaded", vm.Status);
        }

        [Fact]
        public void Dispose_StopsDirtyMirroring()
        {
            var (vm, assets, _, loaded) = Build(new WidgetAsset());
            vm.SetAssets(loaded);
            PropertyMatrixRow row = vm.Rows[0];
            vm.Dispose();

            assets.MarkDirty(loaded[0].Id);
            Assert.False(row.IsDirty);
        }

        // ===== customization(詳細パネルで隠したものは列にも出ない) =====

        private sealed class HideScaleCustomization : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                builder.HideProperty("Scale");
                builder.MoveProperty("Label", "Zed"); // 末尾の別カテゴリへ = 列順も後ろへ
            }
        }

        private sealed class Registration : IDetailCustomizationRegistration
        {
            public Registration(TypeId classId) => ClassId = classId;
            public TypeId ClassId { get; }
            public IDetailCustomization Create() => new HideScaleCustomization();
        }

        [Fact]
        public void Customization_HidesAndReordersColumnCandidates_AndDetailsRows()
        {
            var manager = new FakeAssetManager();
            var registry = new FakeRegistry();
            var loaded = new List<LoadedAsset>();
            foreach (Asset asset in new Asset[] { new WidgetAsset(), new WidgetAsset() })
            {
                AssetId id = NewId();
                manager.Register(id, asset);
                registry.Add(new AssetRecord("/Game/W" + loaded.Count + ".znasset", id, new AssetTypeId(1)));
                loaded.Add(new LoadedAsset(id, "/Game/W" + loaded.Count + ".znasset", asset));
            }
            var customizations = new DetailCustomizationRegistry(null,
                new[] { new Registration(ZenEditor.Reflection.Config.ConfigReflector.TypeIdOf(typeof(WidgetAsset))) });
            var vm = new PropertyMatrixViewModel(manager, new FakeTypes(), registry, new NullEditors(),
                customizations: customizations);
            vm.SetAssets(loaded);

            Assert.Equal(new[] { "Count", "Enabled", "Label" }, vm.ColumnOptions.Select(o => o.Property.Name));

            vm.Source!.RowSelection!.Select(new IndexPath(0));
            Assert.DoesNotContain(vm.Details!.Rows, r => r.Handle?.Desc.Name == "Scale");
            Assert.Contains(vm.Details.Rows, r => r.Header == "Zed");
        }

        // ===== コンテンツブラウザのコマンド =====

        private static (CommandRegistry commands, MenuService menus) BuildContribution()
        {
            var commands = new CommandRegistry();
            var menus = new MenuService(commands, new Keymap());
            var contribution = new PropertyMatrixContribution(
                commands, menus, new FakeAssetManager(), new FakeTypes(), new FakeRegistry(), new NullEditors());
            contribution.Contribute();
            return (commands, menus);
        }

        private static AssetViewItem Item(string path, AssetId id) =>
            new(new ContentItem(System.IO.Path.GetFileNameWithoutExtension(path), path, ContentItemKind.Asset, path, new AssetTypeId(1), id));

        [Fact]
        public void Command_IsRegistered_AndRequiresAnAssetWithId()
        {
            var (commands, _) = BuildContribution();
            Assert.True(commands.TryGet(PropertyMatrixContribution.CommandId, out CommandDescriptor? descriptor));

            var folder = new AssetViewItem(new ContentItem("Things", "/Game/Things", ContentItemKind.Folder));
            Assert.False(descriptor!.CanExecute!(new CommandContext { Selection = new object[] { folder } }));

            AssetId id = NewId();
            var ctx = new CommandContext { Selection = new object[] { folder, Item("/Game/Things/A.znasset", id), Item("/Game/Things/A.znasset", id) } };
            Assert.True(descriptor.CanExecute!(ctx));
            Assert.Equal(new[] { id }, PropertyMatrixContribution.SelectedIds(ctx)); // フォルダ除外 + 重複除去
        }
    }
}
