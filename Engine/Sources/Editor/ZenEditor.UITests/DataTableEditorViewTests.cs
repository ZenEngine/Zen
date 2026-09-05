using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.ViewModels;
using ZenEditor.DataTableEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Data Table エディタのビューをヘッドレス窓に載せ、VM → グリッドソースの結線(動的列・行追加/削除・セル書き込みの型検査・
    /// Undo)を検証する。編集ロジックは Tests/DataTableDocumentTests 側。
    /// </summary>
    public sealed class DataTableEditorViewTests
    {
        private static (DataTableEditorViewModel Vm, DataTableEditorView View, Window Window) Mount()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new DataTableEditorViewModel(provider.GetRequiredService<IAssetManager>());

            var asset = new DataTableAsset();
            asset.Columns.Add(new DataTableColumn { Name = "Hp", Type = DataTableColumnType.Int, Default = "0" });
            asset.Columns.Add(new DataTableColumn { Name = "Label", Type = DataTableColumnType.String });
            asset.Rows.Add(new DataTableRow { Name = "Goblin", Values = { "12", "小鬼" } });
            asset.Rows.Add(new DataTableRow { Name = "Orc", Values = { "40", "" } });
            vm.SetAsset(asset, AssetId.New(), "/Game/Tables/Enemies");

            var view = new DataTableEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1000, Height = 600 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        [AvaloniaFact]
        public void View_BuildsGridColumnsFromTable()
        {
            (DataTableEditorViewModel vm, DataTableEditorView view, _) = Mount();
            var grid = view.FindControl<TreeDataGrid>("Grid");
            Assert.NotNull(vm.Source);
            Assert.Same(vm.Source, grid!.Source);
            Assert.Equal(3, vm.Source!.Columns.Count); // Row Name + 2 列
            Assert.Equal("Row Name", vm.Source.Columns[0].Header);
            Assert.Equal("Hp (Int)", vm.Source.Columns[1].Header);
            Assert.Equal(2, vm.Source.Rows.Count);
            Assert.Equal("Enemies", vm.TabTitle);
            Assert.Equal(new[] { "Hp", "Label" }, vm.Columns.Select(c => c.Name));
        }

        [AvaloniaFact]
        public void AddAndRemoveRow_RebuildsSource_AndUndoRestores()
        {
            (DataTableEditorViewModel vm, _, _) = Mount();
            vm.AddRowCommand.Execute(null);
            Assert.Equal(3, vm.Source!.Rows.Count);
            Assert.Equal(new[] { 2 }, vm.SelectedRowIndices);
            Assert.True(vm.IsDirty);
            Assert.True(vm.Undo.CanUndo);

            vm.RemoveSelectedRowsCommand.Execute(null);
            Assert.Equal(2, vm.Source!.Rows.Count);

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(3, vm.Source!.Rows.Count);
            Assert.Equal("Row", vm.Document!.Asset.Rows[2].Name);
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(2, vm.Source!.Rows.Count);
        }

        [AvaloniaFact]
        public void CellWrite_ValidatesByType_AndRevertsDisplayOnReject()
        {
            (DataTableEditorViewModel vm, _, _) = Mount();
            DataTableRowItem goblin = vm.Source!.Items.First();
            goblin.Cells[0].Text = "abc";                 // Int 列に文字 → 拒否・表示も元へ
            Assert.Equal("12", goblin.Cells[0].Text);
            Assert.Equal("12", vm.Document!.Asset.Rows[0].Values[0]);
            Assert.False(vm.Undo.CanUndo);

            goblin.Cells[0].Text = "99";
            Assert.Equal("99", vm.Document.Asset.Rows[0].Values[0]);
            Assert.True(vm.Undo.CanUndo);

            goblin.Name = "Orc";                          // 重複 → 拒否
            Assert.Equal("Goblin", goblin.Name);
            goblin.Name = "Hobgoblin";
            Assert.Equal("Hobgoblin", vm.Document.Asset.Rows[0].Name);
        }

        [AvaloniaFact]
        public void AddColumn_AddsGridColumn_AndSelectsIt()
        {
            (DataTableEditorViewModel vm, _, _) = Mount();
            vm.NewColumnName = "Speed";
            vm.NewColumnType = DataTableColumnType.Float;
            vm.AddColumnCommand.Execute(null);
            Assert.Equal(4, vm.Source!.Columns.Count);
            Assert.Equal("Speed (Float)", vm.Source.Columns[3].Header);
            Assert.NotNull(vm.SelectedColumn);
            Assert.Equal("Speed", vm.SelectedColumn!.Name);
            Assert.All(vm.Document!.Asset.Rows, r => Assert.Equal("0", r.Values[2]));

            vm.SelectedColumn.Type = DataTableColumnType.Bool; // 列パネルからの型変更 → 変換して組み直し
            Assert.Equal("Speed (Bool)", vm.Source!.Columns[3].Header);
            Assert.Equal("false", vm.Document.Asset.Rows[0].Values[2]);

            vm.RemoveSelectedColumnCommand.Execute(null);
            Assert.Equal(3, vm.Source!.Columns.Count);
        }
    }
}
