using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// DataTableDocument の編集操作: 不変条件(行名/列名一意・セル数=列数)、型検査、通知の種類(構造/セル)、
    /// スナップショットによる Undo 復元。
    /// </summary>
    public class DataTableDocumentTests
    {
        private static DataTableDocument Make(out List<DataTableEdit> edits, out int structure, out List<(int Row, int Col)> cells)
        {
            var doc = new DataTableDocument(DataTableAssetTests.MakeSample());
            var e = new List<DataTableEdit>();
            var c = new List<(int, int)>();
            int s = 0;
            doc.EditCommitted += x => e.Add(x);
            doc.StructureChanged += () => s++;
            doc.CellChanged += (r, col) => c.Add((r, col));
            edits = e;
            cells = c;
            structure = s;
            return doc;
        }

        [Fact]
        public void AddRow_UsesColumnDefaults_AndUniqueName()
        {
            DataTableDocument doc = Make(out List<DataTableEdit> edits, out _, out _);
            int index = doc.AddRow("Goblin");
            Assert.Equal(2, index);
            Assert.Equal("Goblin_1", doc.Asset.Rows[2].Name);
            Assert.Equal(new[] { "0", "1", "" }, doc.Asset.Rows[2].Values);
            Assert.Single(edits);
            Assert.Equal("Add row", edits[0].Label);

            int inserted = doc.AddRow(insertAt: 0);
            Assert.Equal(0, inserted);
            Assert.Equal("Row", doc.Asset.Rows[0].Name);
        }

        [Fact]
        public void SetCell_ValidatesByType_AndSkipsNoOp()
        {
            DataTableDocument doc = Make(out List<DataTableEdit> edits, out _, out List<(int Row, int Col)> cells);
            Assert.False(doc.SetCell(0, 0, "twelve"));       // Int 列に文字 → 拒否
            Assert.Equal("12", doc.Asset.Rows[0].Values[0]);
            Assert.True(doc.SetCell(0, 0, " 13 "));
            Assert.Equal("13", doc.Asset.Rows[0].Values[0]);
            Assert.True(doc.SetCell(0, 0, "13"));            // 同値 → 記録しない
            Assert.Single(edits);
            Assert.Equal(new[] { (0, 0) }, cells);
            Assert.False(doc.SetCell(5, 0, "1"));            // 範囲外
        }

        [Fact]
        public void RenameRow_RejectsEmptyAndDuplicate()
        {
            DataTableDocument doc = Make(out List<DataTableEdit> edits, out _, out List<(int Row, int Col)> cells);
            Assert.False(doc.RenameRow(0, ""));
            Assert.False(doc.RenameRow(0, "Orc"));
            Assert.False(doc.RenameRow(0, "Goblin"));
            Assert.True(doc.RenameRow(0, "Hobgoblin"));
            Assert.Equal("Hobgoblin", doc.Asset.Rows[0].Name);
            Assert.Single(edits);
            Assert.Equal(new[] { (0, -1) }, cells);
        }

        [Fact]
        public void RemoveRows_RemovesInDescendingOrder()
        {
            DataTableDocument doc = Make(out _, out _, out _);
            doc.AddRow("C");
            Assert.True(doc.RemoveRows(new[] { 0, 2, 2, 9 }));
            Assert.Equal(new[] { "Orc" }, doc.Asset.Rows.Select(r => r.Name));
            Assert.False(doc.RemoveRows(new[] { 9 }));
        }

        [Fact]
        public void DuplicateAndMoveRow()
        {
            DataTableDocument doc = Make(out _, out _, out _);
            int dup = doc.DuplicateRow(0);
            Assert.Equal(1, dup);
            Assert.Equal("Goblin_1", doc.Asset.Rows[1].Name);
            Assert.Equal(doc.Asset.Rows[0].Values, doc.Asset.Rows[1].Values);
            Assert.True(doc.MoveRow(2, 0));
            Assert.Equal(new[] { "Orc", "Goblin", "Goblin_1" }, doc.Asset.Rows.Select(r => r.Name));
            Assert.False(doc.MoveRow(0, 0));
        }

        [Fact]
        public void AddColumn_FillsAllRows_AndRemoveColumnShrinksThem()
        {
            DataTableDocument doc = Make(out _, out _, out _);
            int index = doc.AddColumn("Hp", DataTableColumnType.Bool, insertAt: 1);
            Assert.Equal(1, index);
            Assert.Equal("Hp_1", doc.Asset.Columns[1].Name);
            Assert.Equal("false", doc.Asset.Columns[1].Default);
            Assert.All(doc.Asset.Rows, r => Assert.Equal(4, r.Values.Count));
            Assert.Equal("false", doc.Asset.Rows[0].Values[1]);
            Assert.Equal("1.5", doc.Asset.Rows[0].Values[2]);

            Assert.True(doc.RemoveColumn(1));
            Assert.All(doc.Asset.Rows, r => Assert.Equal(3, r.Values.Count));
            Assert.Equal("1.5", doc.Asset.Rows[0].Values[1]);
        }

        [Fact]
        public void SetColumnType_ConvertsOrFallsBackToDefault()
        {
            DataTableDocument doc = Make(out _, out _, out _);
            // Label(String): "小鬼" / "" → Int へ: 通らない値は既定値 0
            Assert.True(doc.SetColumnType(2, DataTableColumnType.Int));
            Assert.Equal("0", doc.Asset.Rows[0].Values[2]);
            Assert.Equal("0", doc.Asset.Rows[1].Values[2]);
            Assert.Equal("0", doc.Asset.Columns[2].Default);
            // Speed(Float "1.5") → String: そのまま残る
            Assert.True(doc.SetColumnType(1, DataTableColumnType.String));
            Assert.Equal("1.5", doc.Asset.Rows[0].Values[1]);
            Assert.False(doc.SetColumnType(1, DataTableColumnType.String));
        }

        [Fact]
        public void RenameColumn_AndDefault_AndMove()
        {
            DataTableDocument doc = Make(out _, out _, out _);
            Assert.False(doc.RenameColumn(0, "Speed"));
            Assert.True(doc.RenameColumn(0, "Health"));
            Assert.Equal("Health", doc.Asset.Columns[0].Name);
            Assert.False(doc.SetColumnDefault(0, "x"));
            Assert.True(doc.SetColumnDefault(0, "5"));
            Assert.Equal("5", doc.Asset.Columns[0].Default);
            Assert.True(doc.MoveColumn(0, 2));
            Assert.Equal(new[] { "Speed", "Label", "Health" }, doc.Asset.Columns.Select(c => c.Name));
            Assert.Equal(new[] { "1.5", "小鬼", "12" }, doc.Asset.Rows[0].Values);
        }

        [Fact]
        public void Restore_RevertsToSnapshot_WithoutCommitting()
        {
            DataTableDocument doc = Make(out List<DataTableEdit> edits, out _, out _);
            doc.AddColumn("Flag", DataTableColumnType.Bool);
            doc.SetCell(0, 3, "true");
            doc.RemoveRows(new[] { 1 });
            Assert.Equal(3, edits.Count);

            int structureBefore = 0;
            doc.StructureChanged += () => structureBefore++;
            doc.Restore(edits[0].Before);
            Assert.Equal(3, edits.Count);                 // Restore は EditCommitted を出さない
            Assert.Equal(1, structureBefore);
            Assert.Equal(3, doc.Asset.Columns.Count);
            Assert.Equal(2, doc.Asset.Rows.Count);
            Assert.Equal("12", doc.Asset.Rows[0].Values[0]);

            doc.Restore(edits[2].After);
            Assert.Equal(4, doc.Asset.Columns.Count);
            Assert.Single(doc.Asset.Rows);
            Assert.Equal("true", doc.Asset.Rows[0].Values[3]);
        }
    }
}
