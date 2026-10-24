using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using Xunit.Abstractions;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 詳細パネルの名前/値 列境界(行内 Border.colsplit)が**全行で同じ X** にあること。
    /// エンティティ経路(コンポーネント見出し+インデント)で、Vector3 / アセット参照 / 空の ResourceRef 配列
    /// (StaticMeshComponent.OverrideMaterials 相当)/ 要素あり配列 を、細いパネル幅とスプリッタ位置を変えて測る。
    /// </summary>
    public class DetailPanelColumnAlignmentTests
    {
        private static readonly AssetTypeId MaterialTypeId = AssetTypeId.Hash("Zen.Material"); // 'MATL'

        private readonly ITestOutputHelper _out;

        public DetailPanelColumnAlignmentTests(ITestOutputHelper output) => _out = output;

        private static TypeRegistry BuildRegistry()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            reg.ApplyOverlay(new ZnType[]
            {
                new ZnClass
                {
                    Id = "MeshLikeComponent",
                    Name = "MeshLikeComponent",
                    BaseId = "SceneComponent",
                    Fields = new[]
                    {
                        new Property { Name = "bCastShadow", Category = "Lighting", Type = ZnTypeRef.Bool },
                        new Property { Name = "Material", Category = "Rendering", Type = ZnTypeRef.ResourceRef(MaterialTypeId) },
                        new Property
                        {
                            Name = "OverrideMaterials", Category = "Rendering",
                            Type = ZnTypeRef.Array(ZnTypeRef.ResourceRef(MaterialTypeId)),
                        },
                        new Property
                        {
                            Name = "FilledMaterials", Category = "Rendering",
                            Type = ZnTypeRef.Array(ZnTypeRef.ResourceRef(MaterialTypeId)),
                        },
                    },
                },
            });
            return reg;
        }

        private static (Window Window, DetailPanelViewModel Vm, ZenEditor.DetailPanel.Views.DetailPanel View) Build(double width)
        {
            TypeRegistry reg = BuildRegistry();
            ZnClass cls = reg.FindClass("MeshLikeComponent")!;
            StructValue values = DefaultValues.ForClass(reg, cls);
            // 要素あり配列(要素行 = ドラッグつまみ+⋯メニュー付き)
            if (values.Field("FilledMaterials") is ArrayValue filled)
            {
                filled.Items.Add(new ScalarValue(string.Empty));
                filled.Items.Add(new ScalarValue(string.Empty));
            }
            var entity = new Entity("E");
            entity.AddComponent(new ComponentInstance(cls, values));

            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(new AssetReferencePropertyEditor(registry: null, types: null, navigator: null,
                thumbnails: null, thumbnailGeneration: null, assetEditors: null, log: null).Create);
            var vm = new DetailPanelViewModel(undo: null, registry: reg,
                selection: new SelectionService(), editors: editors);
            vm.SetEntity(entity);
            // 全展開(配列/struct の子行も測る)
            foreach (DetailRow r in vm.Rows.ToList()) { if (r.IsExpandable) { r.IsExpanded = true; } }
            foreach (DetailRow r in vm.Rows.ToList()) { if (r.IsExpandable) { r.IsExpanded = true; } }

            var view = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };
            var window = new Window { Width = width, Height = 700, Content = view };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            return (window, vm, view);
        }

        private static List<(string Header, double Col0, double Total, double SplitX, double ItemW)> MeasureRows(
            ZenEditor.DetailPanel.Views.DetailPanel view)
        {
            var rows = new List<(string, double, double, double, double)>();
            foreach (Grid grid in view.GetVisualDescendants().OfType<Grid>())
            {
                Border? split = grid.Children.OfType<Border>().FirstOrDefault(b => b.Classes.Contains("colsplit"));
                if (split == null || !grid.IsVisible || grid.DataContext is not DetailRow row || grid.Bounds.Width <= 0)
                {
                    continue;
                }
                ListBoxItem? item = grid.FindAncestorOfType<ListBoxItem>();
                double itemW = item?.Bounds.Width ?? double.NaN;
                Avalonia.Point origin = grid.TranslatePoint(new Avalonia.Point(split.Bounds.X, 0), view) ?? default;
                rows.Add((row.Header, grid.ColumnDefinitions[0].ActualWidth, grid.Bounds.Width, origin.X, itemW));
            }
            return rows;
        }

        [AvaloniaTheory]
        [InlineData(420.0)]
        [InlineData(240.0)]
        public void AllRowsShareTheSameColumnBoundary(double width)
        {
            (Window window, DetailPanelViewModel vm, ZenEditor.DetailPanel.Views.DetailPanel view) = Build(width);
            try
            {
                foreach (double fraction in new[] { 0.4, 0.2, 0.7 })
                {
                    vm.SetNameFraction(fraction);
                    Dispatcher.UIThread.RunJobs();
                    window.UpdateLayout();
                    var rows = MeasureRows(view);
                    Assert.NotEmpty(rows);
                    foreach (var r in rows)
                    {
                        _out.WriteLine($"w={width} f={fraction} {r.Header,-24} col0={r.Col0:0.0} total={r.Total:0.0} item={r.ItemW:0.0} splitX={r.SplitX:0.0}");
                    }
                    double reference = rows[0].SplitX;
                    foreach (var r in rows)
                    {
                        Assert.True(System.Math.Abs(r.SplitX - reference) < 0.5,
                            $"row '{r.Header}' splitX={r.SplitX:0.0} != {reference:0.0} (w={width}, f={fraction})");
                    }
                }
            }
            finally
            {
                window.Close();
            }
        }
    }
}
