using System;
using System.Collections.Generic;
using ZenEditor.DataTable;

namespace ZenEditor.DataTableEditor.Document
{
    /// <summary>1 回の編集の前後(Undo の材料)。スナップショットは表全体のコピー。</summary>
    public sealed class DataTableEdit
    {
        public DataTableEdit(string label, DataTableAsset before, DataTableAsset after)
        {
            Label = label;
            Before = before;
            After = after;
        }

        public string Label { get; }
        public DataTableAsset Before { get; }
        public DataTableAsset After { get; }
    }

    /// <summary>
    /// データテーブルの編集セッション(UI 非依存)。<see cref="DataTableAsset"/> への全ての変更はここを通り、
    /// 変更ごとに表全体のスナップショット前後を取って <see cref="EditCommitted"/> を出す(ホストが Undo へ積む)。
    /// 表は小さい前提なので全体コピーで十分(行数万規模になったら差分化する)。
    /// <list type="bullet">
    ///   <item>行名・列名の一意性と、セル数=列数の不変条件はここが守る。</item>
    ///   <item>セルの値は列の型で正規化する(<see cref="DataTableAsset.TryNormalize"/>)。不正な入力は拒否して false。</item>
    ///   <item>構造が変わる操作(列の増減・型変更・行の増減/並べ替え)は <see cref="StructureChanged"/>、
    ///   セル/名前だけの変更は <see cref="CellChanged"/> を出す(UI がグリッドを組み直すか、セルだけ更新するかの判断用)。</item>
    /// </list>
    /// </summary>
    public sealed class DataTableDocument
    {
        public DataTableDocument(DataTableAsset asset)
        {
            Asset = asset;
            Asset.EnsureShape();
        }

        public DataTableAsset Asset { get; }

        /// <summary>編集が確定した(Undo へ積む・dirty にする)。</summary>
        public event Action<DataTableEdit>? EditCommitted;
        /// <summary>列や行の構成が変わった(グリッドの組み直しが要る)。</summary>
        public event Action? StructureChanged;
        /// <summary>セル 1 つ(または行名)だけが変わった。引数は (行, 列)。列 = -1 は行名。</summary>
        public event Action<int, int>? CellChanged;

        public int RowCount => Asset.Rows.Count;
        public int ColumnCount => Asset.Columns.Count;

        /// <summary>Undo/Redo の適用。スナップショットの内容を表へ写し、構造変更として通知する(EditCommitted は出さない)。</summary>
        public void Restore(DataTableAsset snapshot)
        {
            Asset.CopyTableFrom(snapshot);
            Asset.EnsureShape();
            StructureChanged?.Invoke();
        }

        // ===== 行 =====

        /// <summary>末尾(または <paramref name="insertAt"/>)に新しい行を追加し、その添字を返す。</summary>
        public int AddRow(string? name = null, int insertAt = -1)
        {
            DataTableAsset before = Asset.CloneTable();
            var row = new DataTableRow { Name = Asset.MakeUniqueRowName(name ?? "Row") };
            foreach (DataTableColumn c in Asset.Columns) { row.Values.Add(c.Default); }
            int index = insertAt < 0 || insertAt > Asset.Rows.Count ? Asset.Rows.Count : insertAt;
            Asset.Rows.Insert(index, row);
            Commit("Add row", before);
            return index;
        }

        /// <summary>行を複製して直後に挿入し、その添字を返す。</summary>
        public int DuplicateRow(int index)
        {
            if ((uint)index >= (uint)Asset.Rows.Count) { return -1; }
            DataTableAsset before = Asset.CloneTable();
            DataTableRow copy = Asset.Rows[index].Clone();
            copy.Name = Asset.MakeUniqueRowName(copy.Name);
            Asset.Rows.Insert(index + 1, copy);
            Commit("Duplicate row", before);
            return index + 1;
        }

        /// <summary>複数行を削除する(添字は重複可・順不同)。</summary>
        public bool RemoveRows(IEnumerable<int> indices)
        {
            var set = new SortedSet<int>();
            foreach (int i in indices)
            {
                if ((uint)i < (uint)Asset.Rows.Count) { set.Add(i); }
            }
            if (set.Count == 0) { return false; }
            DataTableAsset before = Asset.CloneTable();
            foreach (int i in set.Reverse()) { Asset.Rows.RemoveAt(i); }
            Commit(set.Count == 1 ? "Remove row" : "Remove rows", before);
            return true;
        }

        /// <summary>行を移動する(from の行を to の位置へ)。</summary>
        public bool MoveRow(int from, int to)
        {
            if ((uint)from >= (uint)Asset.Rows.Count || (uint)to >= (uint)Asset.Rows.Count || from == to) { return false; }
            DataTableAsset before = Asset.CloneTable();
            DataTableRow row = Asset.Rows[from];
            Asset.Rows.RemoveAt(from);
            Asset.Rows.Insert(to, row);
            Commit("Move row", before);
            return true;
        }

        /// <summary>行名を変える。空・重複は拒否。</summary>
        public bool RenameRow(int index, string? newName)
        {
            if ((uint)index >= (uint)Asset.Rows.Count) { return false; }
            newName = (newName ?? string.Empty).Trim();
            if (newName.Length == 0) { return false; }
            DataTableRow row = Asset.Rows[index];
            if (string.Equals(row.Name, newName, StringComparison.Ordinal)) { return false; }
            int existing = Asset.IndexOfRow(newName);
            if (existing >= 0 && existing != index) { return false; }
            DataTableAsset before = Asset.CloneTable();
            row.Name = newName;
            CommitCell("Rename row", before, index, -1);
            return true;
        }

        /// <summary>セルを書く。列の型で正規化し、不正なら false(値は変えない)。同値なら何もしない。</summary>
        public bool SetCell(int row, int column, string? text)
        {
            if ((uint)row >= (uint)Asset.Rows.Count || (uint)column >= (uint)Asset.Columns.Count) { return false; }
            if (!DataTableAsset.TryNormalize(Asset.Columns[column].Type, text, out string normalized)) { return false; }
            DataTableRow r = Asset.Rows[row];
            if (string.Equals(r.Values[column], normalized, StringComparison.Ordinal)) { return true; }
            DataTableAsset before = Asset.CloneTable();
            r.Values[column] = normalized;
            CommitCell("Edit cell", before, row, column);
            return true;
        }

        public string GetCell(int row, int column) =>
            (uint)row < (uint)Asset.Rows.Count && (uint)column < (uint)Asset.Columns.Count ? Asset.Rows[row].Values[column] : string.Empty;

        // ===== 列 =====

        /// <summary>列を追加し(全行に既定値を入れて)その添字を返す。</summary>
        public int AddColumn(string? name, DataTableColumnType type, int insertAt = -1)
        {
            DataTableAsset before = Asset.CloneTable();
            var column = new DataTableColumn
            {
                Name = Asset.MakeUniqueColumnName(name ?? "Column"),
                Type = type,
                Default = DataTableAsset.DefaultValueOf(type),
            };
            int index = insertAt < 0 || insertAt > Asset.Columns.Count ? Asset.Columns.Count : insertAt;
            Asset.Columns.Insert(index, column);
            foreach (DataTableRow row in Asset.Rows) { row.Values.Insert(index, column.Default); }
            Commit("Add column", before);
            return index;
        }

        /// <summary>列とそのセルを全行から外す。</summary>
        public bool RemoveColumn(int index)
        {
            if ((uint)index >= (uint)Asset.Columns.Count) { return false; }
            DataTableAsset before = Asset.CloneTable();
            Asset.Columns.RemoveAt(index);
            foreach (DataTableRow row in Asset.Rows) { row.Values.RemoveAt(index); }
            Commit("Remove column", before);
            return true;
        }

        /// <summary>列名を変える。空・重複は拒否。</summary>
        public bool RenameColumn(int index, string? newName)
        {
            if ((uint)index >= (uint)Asset.Columns.Count) { return false; }
            newName = (newName ?? string.Empty).Trim();
            if (newName.Length == 0) { return false; }
            DataTableColumn column = Asset.Columns[index];
            if (string.Equals(column.Name, newName, StringComparison.Ordinal)) { return false; }
            int existing = Asset.IndexOfColumn(newName);
            if (existing >= 0 && existing != index) { return false; }
            DataTableAsset before = Asset.CloneTable();
            column.Name = newName;
            Commit("Rename column", before);
            return true;
        }

        /// <summary>
        /// 列の型を変える。既存セルは新しい型で正規化し、通らない値は新しい型の既定値へ落とす(UE の構造体変更と同じく非可逆。Undo で戻せる)。
        /// </summary>
        public bool SetColumnType(int index, DataTableColumnType type)
        {
            if ((uint)index >= (uint)Asset.Columns.Count) { return false; }
            DataTableColumn column = Asset.Columns[index];
            if (column.Type == type) { return false; }
            DataTableAsset before = Asset.CloneTable();
            column.Type = type;
            column.Default = DataTableAsset.TryNormalize(type, column.Default, out string d) ? d : DataTableAsset.DefaultValueOf(type);
            foreach (DataTableRow row in Asset.Rows)
            {
                row.Values[index] = DataTableAsset.TryNormalize(type, row.Values[index], out string v) ? v : DataTableAsset.DefaultValueOf(type);
            }
            Commit("Change column type", before);
            return true;
        }

        /// <summary>列の既定値(新規行に入る値)を変える。型で正規化し、不正なら false。</summary>
        public bool SetColumnDefault(int index, string? text)
        {
            if ((uint)index >= (uint)Asset.Columns.Count) { return false; }
            DataTableColumn column = Asset.Columns[index];
            if (!DataTableAsset.TryNormalize(column.Type, text, out string normalized)) { return false; }
            if (string.Equals(column.Default, normalized, StringComparison.Ordinal)) { return true; }
            DataTableAsset before = Asset.CloneTable();
            column.Default = normalized;
            Commit("Change column default", before);
            return true;
        }

        /// <summary>列を移動する(全行のセルも一緒に)。</summary>
        public bool MoveColumn(int from, int to)
        {
            if ((uint)from >= (uint)Asset.Columns.Count || (uint)to >= (uint)Asset.Columns.Count || from == to) { return false; }
            DataTableAsset before = Asset.CloneTable();
            DataTableColumn column = Asset.Columns[from];
            Asset.Columns.RemoveAt(from);
            Asset.Columns.Insert(to, column);
            foreach (DataTableRow row in Asset.Rows)
            {
                string v = row.Values[from];
                row.Values.RemoveAt(from);
                row.Values.Insert(to, v);
            }
            Commit("Move column", before);
            return true;
        }

        // ===== 確定 =====

        private void Commit(string label, DataTableAsset before)
        {
            EditCommitted?.Invoke(new DataTableEdit(label, before, Asset.CloneTable()));
            StructureChanged?.Invoke();
        }

        private void CommitCell(string label, DataTableAsset before, int row, int column)
        {
            EditCommitted?.Invoke(new DataTableEdit(label, before, Asset.CloneTable()));
            CellChanged?.Invoke(row, column);
        }
    }
}
