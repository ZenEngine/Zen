using System;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.Document;

namespace ZenEditor.DataTableEditor.ViewModels
{
    /// <summary>
    /// 列パネルの 1 項目(名前・型・既定値)。書き込みは Document を通す。構造変更で VM が作り直すので、
    /// ここは「今の添字」を持つだけでよい。
    /// </summary>
    public sealed partial class DataTableColumnItem : ObservableObject
    {
        private readonly DataTableDocument _document;
        private bool _syncing;

        public DataTableColumnItem(DataTableDocument document, int index)
        {
            _document = document;
            Index = index;
            DataTableColumn column = document.Asset.Columns[index];
            _syncing = true;
            Name = column.Name;
            Type = column.Type;
            Default = column.Default;
            _syncing = false;
        }

        public int Index { get; }

        /// <summary>行構造体に束縛された表では名前と型は変えられない(既定値だけ編集可)。</summary>
        public bool CanEditSchema => !_document.Asset.IsBoundToStruct;

        public Array TypeChoices => TypeChoicesShared;
        public static Array TypeChoicesShared { get; } = Enum.GetValues(typeof(DataTableColumnType));

        [ObservableProperty]
        public partial string Name { get; set; }

        [ObservableProperty]
        public partial DataTableColumnType Type { get; set; }

        [ObservableProperty]
        public partial string Default { get; set; }

        partial void OnNameChanged(string value)
        {
            if (_syncing) { return; }
            if (!CanEditSchema || !_document.RenameColumn(Index, value))
            {
                _syncing = true;
                try { Name = _document.Asset.Columns[Index].Name; }
                finally { _syncing = false; }
            }
        }

        partial void OnTypeChanged(DataTableColumnType value)
        {
            if (_syncing) { return; }
            if (!CanEditSchema || !_document.SetColumnType(Index, value))
            {
                _syncing = true;
                try { Type = _document.Asset.Columns[Index].Type; }
                finally { _syncing = false; }
            }
        }

        partial void OnDefaultChanged(string value)
        {
            if (_syncing) { return; }
            if (!_document.SetColumnDefault(Index, value))
            {
                _syncing = true;
                try { Default = _document.Asset.Columns[Index].Default; }
                finally { _syncing = false; }
            }
        }
    }
}
