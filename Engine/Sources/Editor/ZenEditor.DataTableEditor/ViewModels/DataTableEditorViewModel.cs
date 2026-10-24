using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.Document;

namespace ZenEditor.DataTableEditor.ViewModels
{
    /// <summary>
    /// Data Table エディタタブ 1 枚ぶんの VM。
    /// <list type="bullet">
    ///   <item>編集の実体は <see cref="Document"/>(UI 非依存)。ここは Undo 登録・dirty・保存・グリッドソースの組み立て・
    ///   行/列の操作コマンドを受け持つ。</item>
    ///   <item>グリッドは TreeDataGrid(平坦ソース)。列は表の列定義から動的に作るので、構造が変わるたびに
    ///   <see cref="Source"/> を作り直す(セル 1 つの変更は該当セルだけ同期)。</item>
    ///   <item>Undo は窓ローカル(<see cref="Undo"/>)。1 操作 = 1 件(Document の EditCommitted)。</item>
    /// </list>
    /// </summary>
    public sealed partial class DataTableEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly IAssetManager _assets;
        private readonly ILogService? _log;
        private bool _applyingUndo;
        private List<DataTableRowItem> _rowItems = new();

        public DataTableEditorViewModel(IAssetManager assets, ILogService? log = null)
        {
            _assets = assets;
            _log = log;
            _assets.DirtyChanged += OnDirtyChanged;
        }

        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        [ObservableProperty]
        public partial DataTableDocument? Document { get; set; }

        /// <summary>グリッドのソース。構造変更で作り直す(ビューは Source を丸ごと差し替える)。</summary>
        [ObservableProperty]
        public partial FlatTreeDataGridSource<DataTableRowItem>? Source { get; set; }

        /// <summary>列パネルの項目(グリッド列と同じ順)。</summary>
        public ObservableCollection<DataTableColumnItem> Columns { get; } = new();

        [ObservableProperty]
        public partial DataTableColumnItem? SelectedColumn { get; set; }

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>"Add Column" に使う名前と型。</summary>
        [ObservableProperty]
        public partial string NewColumnName { get; set; } = "NewColumn";

        [ObservableProperty]
        public partial DataTableColumnType NewColumnType { get; set; } = DataTableColumnType.String;

        public Array TypeChoices => DataTableColumnItem.TypeChoicesShared;

        [ObservableProperty]
        public partial string StatusText { get; set; } = string.Empty;

        /// <summary>行構造体に束縛された表か(列の増減/改名/型変更を止める。既定値と行は編集可)。</summary>
        public bool IsSchemaLocked => Document?.Asset.IsBoundToStruct ?? false;
        public bool CanEditColumns => !IsSchemaLocked;
        public string RowStructText => Document == null ? string.Empty
            : Document.Asset.IsBoundToStruct ? $"Row Struct: {Document.Asset.RowStruct}" : "Free columns";

        public AssetId AssetId { get; private set; }

        // ===== タブ契約 =====
        public string TabTitle => string.IsNullOrEmpty(AssetTitle) ? "Data Table" : AssetTitle;
        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));
        public Action? CloseWindow { get; private set; }
        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.StructureChanged -= RebuildSource;
                Document.CellChanged -= OnCellChanged;
            }
        }

        /// <summary>編集対象を結ぶ(Provider がロード済みで渡す)。</summary>
        public void SetAsset(DataTableAsset asset, AssetId assetId, string virtualPath)
        {
            AssetId = assetId;
            OnPropertyChanged(nameof(AssetId));
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? assetId.ToString() : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && _assets.IsDirty(assetId);
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.StructureChanged -= RebuildSource;
                Document.CellChanged -= OnCellChanged;
            }
            var doc = new DataTableDocument(asset);
            doc.EditCommitted += OnEditCommitted;
            doc.StructureChanged += RebuildSource;
            doc.CellChanged += OnCellChanged;
            Document = doc;
            RebuildSource();
            OnPropertyChanged(nameof(IsSchemaLocked));
            OnPropertyChanged(nameof(CanEditColumns));
            OnPropertyChanged(nameof(RowStructText));
            AddColumnCommand.NotifyCanExecuteChanged();
            RemoveSelectedColumnCommand.NotifyCanExecuteChanged();
        }

        // ===== グリッド =====

        /// <summary>選択行の添字(Document 上)。</summary>
        public IReadOnlyList<int> SelectedRowIndices
        {
            get
            {
                if (Source?.RowSelection == null) { return Array.Empty<int>(); }
                var list = new List<int>();
                foreach (DataTableRowItem? item in Source.RowSelection.SelectedItems)
                {
                    if (item == null) { continue; }
                    int index = item.Index;
                    if (index >= 0) { list.Add(index); }
                }
                list.Sort();
                return list;
            }
        }

        private void RebuildSource()
        {
            DataTableDocument? doc = Document;
            if (doc == null) { Source = null; Columns.Clear(); return; }

            // 選択は行名で引き継ぐ(行の同一性はキー=行名)。
            var selectedNames = new HashSet<string>(StringComparer.Ordinal);
            if (Source?.RowSelection != null)
            {
                foreach (DataTableRowItem? item in Source.RowSelection.SelectedItems)
                {
                    if (item != null) { selectedNames.Add(item.Row.Name); }
                }
            }
            int selectedColumnIndex = SelectedColumn?.Index ?? -1;

            _rowItems = doc.Asset.Rows.Select(r => new DataTableRowItem(doc, r)).ToList();
            var source = new FlatTreeDataGridSource<DataTableRowItem>(_rowItems);
            source.Columns.Add(new TextColumn<DataTableRowItem, string>(
                "Row Name",
                r => r.Name,
                (r, v) => r.Name = v ?? string.Empty,
                new GridLength(160, GridUnitType.Pixel),
                new TextColumnOptions<DataTableRowItem> { IsTextSearchEnabled = true, CanUserSortColumn = false }));
            for (int c = 0; c < doc.Asset.Columns.Count; c++)
            {
                int column = c;
                DataTableColumn def = doc.Asset.Columns[c];
                source.Columns.Add(new TextColumn<DataTableRowItem, string>(
                    $"{def.Name} ({def.Type})",
                    r => r.Cells[column].Text,
                    (r, v) => r.Cells[column].Text = v ?? string.Empty,
                    new GridLength(140, GridUnitType.Pixel),
                    new TextColumnOptions<DataTableRowItem> { CanUserSortColumn = false }));
            }
            if (source.RowSelection != null)
            {
                source.RowSelection.SingleSelect = false;
                for (int i = 0; i < _rowItems.Count; i++)
                {
                    if (selectedNames.Contains(_rowItems[i].Row.Name)) { source.RowSelection.Select(i); }
                }
            }
            Source = source;

            Columns.Clear();
            for (int c = 0; c < doc.Asset.Columns.Count; c++) { Columns.Add(new DataTableColumnItem(doc, c)); }
            SelectedColumn = selectedColumnIndex >= 0 && selectedColumnIndex < Columns.Count ? Columns[selectedColumnIndex] : null;
            StatusText = $"{doc.RowCount} rows × {doc.ColumnCount} columns";
        }

        private void OnCellChanged(int row, int column)
        {
            if ((uint)row >= (uint)_rowItems.Count) { return; }
            DataTableRowItem item = _rowItems[row];
            if (column < 0) { item.SyncName(item.Row.Name); }
            else if ((uint)column < (uint)item.Cells.Count) { item.Cells[column].Sync(item.Row.Values[column]); }
        }

        // ===== 行 / 列コマンド =====

        [RelayCommand]
        private void AddRow()
        {
            if (Document == null) { return; }
            IReadOnlyList<int> selected = SelectedRowIndices;
            int index = Document.AddRow(insertAt: selected.Count > 0 ? selected[^1] + 1 : -1);
            SelectRow(index);
        }

        [RelayCommand]
        private void DuplicateRow()
        {
            if (Document == null) { return; }
            IReadOnlyList<int> selected = SelectedRowIndices;
            if (selected.Count == 0) { return; }
            int index = Document.DuplicateRow(selected[^1]);
            SelectRow(index);
        }

        [RelayCommand]
        private void RemoveSelectedRows()
        {
            if (Document == null) { return; }
            Document.RemoveRows(SelectedRowIndices);
        }

        [RelayCommand]
        private void MoveRowUp() => MoveSelectedRow(-1);

        [RelayCommand]
        private void MoveRowDown() => MoveSelectedRow(+1);

        private void MoveSelectedRow(int delta)
        {
            if (Document == null) { return; }
            IReadOnlyList<int> selected = SelectedRowIndices;
            if (selected.Count != 1) { return; }
            int to = selected[0] + delta;
            if (Document.MoveRow(selected[0], to)) { SelectRow(to); }
        }

        private void SelectRow(int index)
        {
            if (Source?.RowSelection == null || index < 0 || index >= _rowItems.Count) { return; }
            Source.RowSelection.Clear();
            Source.RowSelection.Select(index);
        }

        [RelayCommand(CanExecute = nameof(CanEditColumns))]
        private void AddColumn()
        {
            if (Document == null || IsSchemaLocked) { return; }
            int index = Document.AddColumn(NewColumnName, NewColumnType);
            SelectedColumn = index >= 0 && index < Columns.Count ? Columns[index] : null;
        }

        [RelayCommand(CanExecute = nameof(CanEditColumns))]
        private void RemoveSelectedColumn()
        {
            if (Document == null || SelectedColumn == null || IsSchemaLocked) { return; }
            Document.RemoveColumn(SelectedColumn.Index);
        }

        [RelayCommand]
        private void MoveColumnLeft() => MoveSelectedColumn(-1);

        [RelayCommand]
        private void MoveColumnRight() => MoveSelectedColumn(+1);

        private void MoveSelectedColumn(int delta)
        {
            if (Document == null || SelectedColumn == null) { return; }
            int from = SelectedColumn.Index;
            int to = from + delta;
            if (Document.MoveColumn(from, to)) { SelectedColumn = Columns[to]; }
        }

        // ===== Undo / dirty / 保存 =====

        private void OnEditCommitted(DataTableEdit edit)
        {
            if (_applyingUndo || Document == null) { return; }
            DataTableDocument doc = Document;
            Undo.Push(edit.Label,
                undo: () => { _applyingUndo = true; try { doc.Restore(edit.Before); } finally { _applyingUndo = false; } },
                redo: () => { _applyingUndo = true; try { doc.Restore(edit.After); } finally { _applyingUndo = false; } });
            MarkDirty();
        }

        private void MarkDirty()
        {
            if (AssetId.IsValid) { _assets.MarkDirty(AssetId); }
            IsDirty = true;
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id != AssetId) { return; }
            Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (Document == null || !AssetId.IsValid) { return; }
            try
            {
                await _assets.SaveAsync(Document.Asset);
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Failed to save data table '{AssetTitle}': {ex.Message}", "DataTable");
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();
    }
}
