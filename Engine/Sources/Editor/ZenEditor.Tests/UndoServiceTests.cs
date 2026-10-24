using System;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    public class UndoServiceTests
    {
        private static void Push(UndoRedoHistory u, Action? undo = null, Action? redo = null) =>
            u.Push("op", undo ?? (() => { }), redo ?? (() => { }));

        [Fact]
        public void Scope_FoldsPushes_IntoSingleUndo()
        {
            var u = new UndoRedoHistory();
            using (u.BeginScope("batch"))
            {
                Push(u);
                Push(u);
            }

            Assert.True(u.CanUndo);
            u.Undo();
            Assert.False(u.CanUndo); // 2 件が 1 件に畳まれている
        }

        [Fact]
        public void Scope_ClosesBatch_OnException()
        {
            var u = new UndoRedoHistory();

            Assert.Throws<InvalidOperationException>((Action)(() =>
            {
                using (u.BeginScope("batch"))
                {
                    Push(u);
                    throw new InvalidOperationException("boom");
                }
            }));

            // バッチが閉じている＝Undo がガードでブロックされず機能する。
            // (例外前の Push は 1 件の Undo として確定している)
            Assert.True(u.CanUndo);
            u.Undo();
            Assert.True(u.CanRedo);
        }

        [Fact]
        public void Scope_Nested_CommitsOnceAtOutermost()
        {
            var u = new UndoRedoHistory();
            using (u.BeginScope("outer"))
            {
                Push(u);
                using (u.BeginScope("inner"))
                {
                    Push(u);
                }
                // 内側 Dispose ではまだ確定しない。
                Assert.False(u.CanUndo);
            }

            Assert.True(u.CanUndo);
            u.Undo();
            Assert.False(u.CanUndo); // 全体で 1 件
        }

        [Fact]
        public void History_ListsLabelsChronologically_WithAppliedBoundary()
        {
            var u = new UndoRedoHistory();
            u.Push("A", () => { }, () => { });
            u.Push("B", () => { }, () => { });
            u.Push("C", () => { }, () => { });
            u.Undo(); // C を取り消し

            Assert.Equal(new[] { "A", "B", "C" }, u.History.Select(h => h.Label).ToArray());
            Assert.Equal(2, u.AppliedCount); // A,B 適用 / C はやり直し可能
        }

        [Fact]
        public void JumpTo_MovesToArbitraryPoint()
        {
            int value = 0;
            var u = new UndoRedoHistory();
            void Op(int from, int to) => u.Push($"{to}", () => value = from, () => value = to);

            value = 1; Op(0, 1);
            value = 2; Op(1, 2);
            value = 3; Op(2, 3);

            u.JumpTo(1); // A だけ適用された状態へ
            Assert.Equal(1, value);
            Assert.Equal(1, u.AppliedCount);

            u.JumpTo(3); // 最後まで redo
            Assert.Equal(3, value);

            u.JumpTo(0); // 初期状態へ
            Assert.Equal(0, value);
            Assert.False(u.CanUndo);
            Assert.True(u.CanRedo);
        }

        [Fact]
        public void JumpTo_Clamps_OutOfRange()
        {
            var u = new UndoRedoHistory();
            u.Push("A", () => { }, () => { });
            u.JumpTo(99); // total 超え → 全適用のまま
            Assert.Equal(1, u.AppliedCount);
            u.JumpTo(-5); // 0 未満 → 初期状態
            Assert.Equal(0, u.AppliedCount);
        }

        [Fact]
        public void Scope_UsesBatchLabel_InHistory()
        {
            var u = new UndoRedoHistory();
            using (u.BeginScope("Move Actors"))
            {
                Push(u);
                Push(u);
            }
            Assert.Equal(new[] { "Move Actors" }, u.History.Select(h => h.Label).ToArray());
        }

        [Fact]
        public void Scope_DoubleDispose_IsHarmless()
        {
            var u = new UndoRedoHistory();
            using (u.BeginScope("outer"))
            {
                IDisposable inner = u.BeginScope("inner");
                Push(u);
                inner.Dispose();
                inner.Dispose(); // 二重 Dispose しても外側を巻き込まない
                Push(u);
            }

            Assert.True(u.CanUndo);
            u.Undo();
            Assert.False(u.CanUndo); // outer 1 件に正しく畳まれている
        }
    }
}
