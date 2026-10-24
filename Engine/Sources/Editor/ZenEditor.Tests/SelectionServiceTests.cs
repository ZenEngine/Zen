using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    public class SelectionServiceTests
    {
        private sealed class Node { public string Name = ""; }

        [Fact]
        public void SetSelection_RecordsUndo_AndRestores()
        {
            var a = new Node { Name = "A" };
            var b = new Node { Name = "B" };
            var c = new Node { Name = "C" };

            var undo = new UndoRedoHistory();
            var sel = new SelectionService(undo);

            sel.SetSelection(new object[] { a });
            Assert.Equal(new object[] { a }, sel.Selection);
            Assert.True(undo.CanUndo);

            sel.SetSelection(new object[] { b, c });
            Assert.Equal(2, sel.Selection.Count);

            undo.Undo();
            Assert.Equal(new object[] { a }, sel.Selection);

            undo.Undo();
            Assert.Empty(sel.Selection);

            undo.Redo();
            Assert.Equal(new object[] { a }, sel.Selection);

            undo.Redo();
            Assert.Equal(2, sel.Selection.Count);
        }

        [Fact]
        public void SetSelection_SameSelection_IsNoOp()
        {
            var a = new Node { Name = "A" };
            var undo = new UndoRedoHistory();
            var sel = new SelectionService(undo);

            sel.SetSelection(new object[] { a });
            sel.SetSelection(new object[] { a }); // 同一 → 記録しない

            // 1 回分だけ Undo できる。
            undo.Undo();
            Assert.Empty(sel.Selection);
            Assert.False(undo.CanUndo);
        }

        [Fact]
        public void Restore_NotifiesWatchers_WithNullSource()
        {
            var a = new Node { Name = "A" };
            var undo = new UndoRedoHistory();
            var sel = new SelectionService(undo);

            object? lastSource = "init";
            int changes = 0;
            sel.Changed += s => { lastSource = s; changes++; };

            sel.SetSelection(new object[] { a }, source: "outliner");
            Assert.Equal("outliner", lastSource);

            undo.Undo();
            Assert.Null(lastSource);      // 復元は source=null で全 watcher へ
            Assert.True(changes >= 2);
        }
    }
}
