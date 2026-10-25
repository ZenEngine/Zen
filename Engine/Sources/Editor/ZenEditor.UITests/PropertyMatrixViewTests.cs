using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using CommunityToolkit.Mvvm.ComponentModel;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.PropertyMatrix;
using ZenEditor.Reflection;

namespace ZenEditor.UITests
{
    /// <summary>
    /// プロパティマトリクスのビューをヘッドレス窓に載せ、VM → TreeDataGrid の結線(列/セル編集子の実体化)と、
    /// アセット側の変更(INPC)がセル編集子へ追従すること、セル編集が Undo 履歴と dirty に載ることを検証する。
    /// スキーマ結合/選択→詳細パネルのロジックは Tests/PropertyMatrixTests 側。
    /// </summary>
    public sealed partial class PropertyMatrixViewTests
    {
        /// <summary>INPC 持ちのアセット(Texture2DAsset と同じ [ObservableProperty] 流儀)。</summary>
        private sealed partial class LampAsset : Asset
        {
            [ObservableProperty]
            public partial float Intensity { get; set; } = 1f;

            [ObservableProperty]
            public partial bool CastShadows { get; set; } = true;

            [ObservableProperty]
            public partial string Label { get; set; } = "lamp";
        }

        private sealed class FakeAssetManager : IAssetManager
        {
            private readonly Dictionary<AssetId, Asset> _assets = new();
            private readonly HashSet<AssetId> _dirty = new();
            public bool IsDirty(AssetId id) => _dirty.Contains(id);
            public IReadOnlyCollection<AssetId> DirtyAssets => _dirty;
            public void MarkDirty(AssetId id) { if (id.IsValid && _dirty.Add(id)) DirtyChanged?.Invoke(new AssetDirtyChanged(id, true)); }
            public void ClearDirty(AssetId id) { if (_dirty.Remove(id)) DirtyChanged?.Invoke(new AssetDirtyChanged(id, false)); }
            public event Action<AssetDirtyChanged>? DirtyChanged;
            public Task<AssetHandle<T>> LoadAssetAsync<T>(AssetId id, CancellationToken cancellationToken = default) where T : Asset =>
                Task.FromResult(_assets.ContainsKey(id) ? new AssetHandle<T>(id) : default);
            public Task SaveAsync(Asset assetToSave) { ClearDirty(assetToSave.AssetId); return Task.CompletedTask; }
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public System.Threading.Tasks.Task ReplaceAsync(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();
            public event Action<AssetId>? Saved { add { } remove { } }
            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset { _assets[id] = asset; return new AssetHandle<T>(id); }
            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset
            {
                if (_assets.TryGetValue(handle.Id, out Asset? a) && a is T t) { asset = t; return true; }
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
            public IEnumerable<AssetRecord> Enumerate() => Array.Empty<AssetRecord>();
            public bool TryGetAsset(string virtualPath, out AssetRecord record) { record = default; return false; }
            public bool TryGetAsset(AssetId id, out AssetRecord record) { record = default; return false; }
        }

        private static (PropertyMatrixViewModel Vm, PropertyMatrixView View, Window Window, FakeAssetManager Assets, LampAsset[] Lamps) Mount()
        {
            var assets = new FakeAssetManager();
            var lamps = new[] { new LampAsset { Intensity = 1f }, new LampAsset { Intensity = 2f, CastShadows = false } };
            var loaded = new List<LoadedAsset>();
            for (int i = 0; i < lamps.Length; i++)
            {
                AssetId id = AssetId.New();
                assets.Register(id, lamps[i]);
                loaded.Add(new LoadedAsset(id, $"/Game/Lamps/Lamp{i}.znasset", lamps[i]));
            }
            var vm = new PropertyMatrixViewModel(assets, new FakeTypes(), new FakeRegistry(), new PropertyEditorRegistry());
            vm.SetAssets(loaded);

            var view = new PropertyMatrixView { DataContext = vm };
            var window = new Window { Width = 1200, Height = 600 };
            // TreeDataGrid のコントロールテーマは本番では App.axaml が取り込む(SceneOutliner/PakExplorer と同じ)。
            // ヘッドレスの最小アプリには無いので窓に足す = 無いと行/セルが実体化されず何も検証できない。
            // Content を載せる前に足すこと(論理ツリーへ付いた後に足してもテーマは再解決されない)。
            window.Styles.Add(new Avalonia.Markup.Xaml.Styling.StyleInclude(new Uri("avares://ZenEditor.UITests/"))
            {
                Source = new Uri("avares://Avalonia.Controls.TreeDataGrid/Themes/Fluent.axaml"),
            });
            window.Content = view;
            window.Show();
            // TreeDataGrid の行/セル実体化は「Source 適用 → プレゼンタ生成 → 次のレイアウト」と段階を踏むので、
            // 待ちジョブを流してからもう一度レイアウトする。
            Settle(window);
            return (vm, view, window, assets, lamps);
        }

        private static void Settle(Window window)
        {
            for (int i = 0; i < 3; i++)
            {
                Avalonia.Threading.Dispatcher.UIThread.RunJobs();
                window.UpdateLayout();
            }
        }

        [AvaloniaFact]
        public void View_BindsSource_AndRealizesCellEditors()
        {
            (PropertyMatrixViewModel vm, PropertyMatrixView view, Window window, _, _) = Mount();
            var grid = view.FindControl<TreeDataGrid>("Grid");
            Assert.NotNull(vm.Source);
            Assert.Same(vm.Source, grid!.Source);
            // Name / Type / Intensity / CastShadows / Label / Path
            Assert.Equal(6, vm.Source!.Columns.Count);
            Assert.Equal("Intensity", vm.Source.Columns[2].Header);

            // 行 2 本 × 数値列 1 本 = FloatBox 2 個、bool 列 = CheckBox 2 個がセルとして実体化されている。
            FloatBox[] numbers = view.GetVisualDescendants().OfType<FloatBox>().ToArray();
            Assert.Equal(2, numbers.Length);
            Assert.Equal(new[] { 1.0, 2.0 }, numbers.Select(n => n.Value).OrderBy(v => v));
            Assert.Equal(2, view.GetVisualDescendants().OfType<CheckBox>().Count(c => c.GetVisualAncestors().OfType<TreeDataGrid>().Any()));
            window.Close();
        }

        [AvaloniaFact]
        public void AssetChange_RefreshesCell_AndCellEdit_MarksDirtyWithUndo()
        {
            (PropertyMatrixViewModel vm, PropertyMatrixView view, Window window, FakeAssetManager assets, LampAsset[] lamps) = Mount();
            FloatBox first = view.GetVisualDescendants().OfType<FloatBox>().First(n => Math.Abs(n.Value - 1.0) < 1e-6);

            // アセット側(他エディタ相当)の変更 → INPC → セル再読込。
            lamps[0].Intensity = 7f;
            Assert.Equal(7.0, first.Value, 6);
            Assert.False(vm.Rows[0].IsDirty); // 表を経由しない変更は(INPC 無しの Fake なので)dirty にならない

            // セル編集(ユーザー入力の確定 = 編集セッション) → アセットへ write-through + dirty + Undo。
            // Value のプログラム代入は ValueChanged を出さない(エコー防止)ので、実際の編集経路を通す。
            first.BeginEdit();
            first.Text = "3.5";
            first.CommitEdit();
            Assert.Equal(3.5f, lamps[0].Intensity);
            Assert.True(assets.IsDirty(vm.Rows[0].AssetId));
            Assert.True(vm.Rows[0].IsDirty);
            Assert.Equal(1, vm.DirtyCount);
            Assert.True(vm.UndoEditCommand.CanExecute(null));

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(7f, lamps[0].Intensity);
            Assert.Equal(7.0, first.Value, 6);
            window.Close();
        }

        [AvaloniaFact]
        public void Unpin_RemovesColumn_AndKeepsSelection()
        {
            (PropertyMatrixViewModel vm, PropertyMatrixView view, Window window, _, _) = Mount();
            vm.Source!.RowSelection!.Select(new IndexPath(1));
            Assert.Single(vm.SelectedRows);
            Assert.Equal("Lamp1", vm.SelectedRows[0].Name);

            vm.ColumnOptions.First(o => o.Property.Name == "Intensity").IsPinned = false;
            Settle(window);

            var grid = view.FindControl<TreeDataGrid>("Grid");
            Assert.Same(vm.Source, grid!.Source);
            Assert.Equal(5, vm.Source!.Columns.Count);
            // 表からは数値セルが消える(右の詳細パネルには選択行の Intensity 編集子が残る)。
            Assert.DoesNotContain(view.GetVisualDescendants().OfType<FloatBox>(),
                n => n.GetVisualAncestors().OfType<TreeDataGrid>().Any());
            Assert.Single(view.GetVisualDescendants().OfType<FloatBox>());
            Assert.Single(vm.SelectedRows);
            Assert.Equal("Lamp1", vm.SelectedRows[0].Name);
            Assert.Equal("LampAsset", vm.Details!.ObjectTitle); // 単一選択はクラス名見出し
            window.Close();
        }
    }
}
