using System.Collections.Generic;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.Document;

namespace ZenEditor.DataTableEditor.ViewModels
{
    /// <summary>
    /// グリッドの 1 セル。<see cref="Text"/> への書き込みは Document(型検査+Undo)を通し、拒否されたら表示値を元へ戻す。
    /// </summary>
    public sealed partial class DataTableCellItem : ObservableObject
    {
        private readonly DataTableRowItem _row;
        private readonly int _column;
        private bool _syncing;

        public DataTableCellItem(DataTableRowItem row, int column, string text)
        {
            _row = row;
            _column = column;
            Text = text;
        }

        [ObservableProperty]
        public partial string Text { get; set; }

        /// <summary>Document 側の値で表示を上書きする(Undo・拒否時の巻き戻し)。Document へは書かない。</summary>
        public void Sync(string text)
        {
            _syncing = true;
            try { Text = text; }
            finally { _syncing = false; }
        }

        partial void OnTextChanged(string value)
        {
            if (_syncing) { return; }
            int rowIndex = _row.Index;
            if (rowIndex < 0 || !_row.Document.SetCell(rowIndex, _column, value))
            {
                Sync(_row.Document.GetCell(rowIndex, _column)); // 不正入力 → 元の値へ
            }
        }
    }

    /// <summary>グリッドの 1 行。行名 + 列順のセル。</summary>
    public sealed partial class DataTableRowItem : ObservableObject
    {
        private bool _syncing;

        public DataTableRowItem(DataTableDocument document, DataTableRow row)
        {
            Document = document;
            Row = row;
            Name = row.Name;
            var cells = new List<DataTableCellItem>(row.Values.Count);
            for (int i = 0; i < row.Values.Count; i++) { cells.Add(new DataTableCellItem(this, i, row.Values[i])); }
            Cells = cells;
        }

        public DataTableDocument Document { get; }
        public DataTableRow Row { get; }
        public IReadOnlyList<DataTableCellItem> Cells { get; }

        /// <summary>Document 上の現在の添字(並べ替え後も参照で引く)。-1 = もう表に無い。</summary>
        public int Index => Document.Asset.Rows.IndexOf(Row);

        [ObservableProperty]
        public partial string Name { get; set; }

        public void SyncName(string name)
        {
            _syncing = true;
            try { Name = name; }
            finally { _syncing = false; }
        }

        partial void OnNameChanged(string value)
        {
            if (_syncing) { return; }
            int index = Index;
            if (index < 0 || !Document.RenameRow(index, value))
            {
                SyncName(Row.Name); // 空・重複 → 元の名前へ
            }
        }
    }
}
