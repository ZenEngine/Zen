using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.UiLayout;
using ZenEditor.UiLayoutEditor.Model;
using ZenEditor.UiLayoutEditor.TestSupport;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests.UiLayout
{
    /// <summary>
    /// UI レイアウトの構造編集(<see cref="UiLayoutDocument"/>)。置けるかどうかはウィジェット作法(子の数)だけで決まり、
    /// Undo はノードの同一性を保つ(詳細パネルのプロパティ Undo が掴むスロットを壊さない)。
    /// </summary>
    public sealed class UiLayoutDocumentTests
    {
        private static UiLayoutDocument NewDocument(out UiWidgetNode root, out UndoRedoHistory undo)
        {
            TypeRegistry registry = UiLayoutTestFixture.Registry();
            root = UiLayoutJson.Parse(UiLayoutTestFixture.EmptyOverlayMarkup, registry, out string? error)!;
            Assert.Null(error);
            undo = new UndoRedoHistory();
            return new UiLayoutDocument(root, registry, UiLayoutTestFixture.Catalog(), undo);
        }

        private static IEnumerable<string> Types(UiWidgetNode parent) => parent.Children.Select(c => c.Type.Name);

        [Fact]
        public void Insert_IntoContainer_UndoRedoKeepTheSameNode()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode? text = doc.Insert("UiTextBlock", root, 0);

            Assert.NotNull(text);
            Assert.Same(root, text!.Parent);
            undo.Undo();
            Assert.Empty(root.Children);
            Assert.Null(text.Parent);
            undo.Redo();
            Assert.Same(text, Assert.Single(root.Children)); // 作り直さない
        }

        [Fact]
        public void Insert_UsesTheDesignerTemplateFromTheCatalog_SoNewWidgetsAreVisible()
        {
            // 既定値のままだと空文字で映らないテキストも、パレットから置けば C++ の ApplyDesignerDefaults の値を持つ。
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out _);
            UiWidgetNode text = doc.Insert("UiTextBlock", root, 0)!;
            Assert.Equal("Text", ((ScalarValue)text.Properties.Fields["_text"]).Boxed);

            UiWidgetNode stack = doc.Insert("UiStackPanel", root, 1)!; // テンプレートの無い型はスキーマ既定のまま
            Assert.NotNull(stack);
        }

        [Fact]
        public void Insert_RespectsTheWidgetsChildCapacity()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode text = doc.Insert("UiTextBlock", root, 0)!;
            UiWidgetNode scroll = doc.Insert("UiScrollBox", root, 1)!;

            Assert.Null(doc.Insert("UiTextBlock", text, 0));        // リーフは子を持たない
            UiWidgetNode button = doc.Insert("UiButton", root, 2)!;
            Assert.NotNull(doc.Insert("UiTextBlock", button, 0));   // ボタンの中身は 1 つ(UMG と同じ)
            Assert.Null(doc.Insert("UiTextBlock", button, 1));
            Assert.NotNull(doc.Insert("UiTextBlock", scroll, 0));   // ScrollBox は 1 つだけ
            Assert.Null(doc.Insert("UiTextBlock", scroll, 1));
            Assert.Null(doc.Insert("NoSuchWidget", root, 0));       // スキーマに無い型
            Assert.Equal(5, undo.History.Count);                    // 拒否は履歴を汚さない
        }

        [Fact]
        public void ResolveDrop_MapsRowPositionsToParentAndIndex()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out _);
            UiWidgetNode a = doc.Insert("UiTextBlock", root, 0)!;
            UiWidgetNode stack = doc.Insert("UiStackPanel", root, 1)!;

            Assert.Equal((root, 0), doc.ResolveDrop(a, UiDropPosition.Before));
            Assert.Equal((root, 1), doc.ResolveDrop(a, UiDropPosition.After));
            Assert.Null(doc.ResolveDrop(a, UiDropPosition.Inside));          // テキストの中へは入れない
            Assert.Equal((stack, 0), doc.ResolveDrop(stack, UiDropPosition.Inside));
            Assert.Null(doc.ResolveDrop(root, UiDropPosition.Before));       // ルートは 1 つ
            Assert.Equal((root, 2), doc.ResolveDrop(root, UiDropPosition.Inside));
        }

        [Fact]
        public void Move_ReordersWithinParent_AndUndoRestoresOrder()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode a = doc.Insert("UiTextBlock", root, 0)!;
            UiWidgetNode b = doc.Insert("UiButton", root, 1)!;
            UiWidgetNode c = doc.Insert("UiGrid", root, 2)!;

            Assert.True(doc.MoveBy(a, +1));
            Assert.Equal(new[] { b, a, c }, root.Children);
            Assert.True(doc.MoveBy(c, -1));
            Assert.Equal(new[] { b, c, a }, root.Children);
            Assert.False(doc.MoveBy(b, -1)); // 先頭より前は無い

            undo.Undo();
            undo.Undo();
            Assert.Equal(new[] { a, b, c }, root.Children);
        }

        [Fact]
        public void Move_ReparentsIntoContainer_ButNeverIntoItsOwnSubtree()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode stack = doc.Insert("UiStackPanel", root, 0)!;
            UiWidgetNode inner = doc.Insert("UiOverlay", stack, 0)!;
            UiWidgetNode text = doc.Insert("UiTextBlock", root, 1)!;

            Assert.Null(doc.ResolveDrop(inner, UiDropPosition.Inside, moving: stack)); // 自分の子孫へは入れない
            Assert.Null(doc.ResolveDrop(stack, UiDropPosition.Inside, moving: stack));
            Assert.Null(doc.ResolveDrop(root, UiDropPosition.Inside, moving: root));   // ルートは動かない

            (UiWidgetNode parent, int index) = doc.ResolveDrop(inner, UiDropPosition.Inside, moving: text)!.Value;
            Assert.True(doc.Move(text, parent, index));
            Assert.Same(inner, text.Parent);
            Assert.Equal(new[] { "UiStackPanel" }, Types(root));

            undo.Undo();
            Assert.Same(root, text.Parent);
            Assert.Equal(1, text.IndexInParent);
        }

        [Fact]
        public void Move_WithinAFullSingleChildParent_IsStillAllowed()
        {
            // 同じ親の中の並べ替えは子の数を増やさない(満杯の ScrollBox の子でも判定が通る)。
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out _);
            UiWidgetNode scroll = doc.Insert("UiScrollBox", root, 0)!;
            UiWidgetNode only = doc.Insert("UiTextBlock", scroll, 0)!;
            UiWidgetNode other = doc.Insert("UiTextBlock", root, 1)!;

            Assert.NotNull(doc.ResolveDrop(only, UiDropPosition.Before, moving: only));
            Assert.Null(doc.ResolveDrop(only, UiDropPosition.Before, moving: other)); // よそから入れるのは満杯
        }

        [Fact]
        public void Remove_UndoPutsTheSameNodeBack_SoPropertyUndoStillApplies()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            doc.Insert("UiButton", root, 0);
            UiWidgetNode text = doc.Insert("UiTextBlock", root, 1)!;
            StructValue properties = text.Properties;

            Assert.True(doc.Remove(text));
            Assert.False(doc.Remove(root)); // ルートは消せない
            undo.Undo();

            Assert.Same(text, root.Children[1]);
            Assert.Same(properties, root.Children[1].Properties);
        }

        [Fact]
        public void Duplicate_DeepClonesTheSubtreeRightAfterTheOriginal()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out _);
            UiWidgetNode button = doc.Insert("UiButton", root, 0)!;
            UiWidgetNode label = doc.Insert("UiTextBlock", button, 0)!;
            ((ScalarValue)label.Properties.Fields["_text"]).Boxed = "OK";

            UiWidgetNode clone = doc.Duplicate(button)!;

            Assert.Equal(1, clone.IndexInParent);
            UiWidgetNode clonedLabel = Assert.Single(clone.Children);
            Assert.NotSame(label, clonedLabel);
            Assert.NotSame(label.Properties, clonedLabel.Properties);
            Assert.Equal("OK", ((ScalarValue)clonedLabel.Properties.Fields["_text"]).Boxed);
        }

        [Fact]
        public void DefaultPlacement_PrefersSelection_ThenSibling_ThenRoot()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out _);
            UiWidgetNode stack = doc.Insert("UiStackPanel", root, 0)!;
            UiWidgetNode text = doc.Insert("UiTextBlock", stack, 0)!;
            UiWidgetNode scroll = doc.Insert("UiScrollBox", root, 1)!;
            UiWidgetNode scrolled = doc.Insert("UiTextBlock", scroll, 0)!;

            Assert.Equal((stack, 1), doc.DefaultPlacement(stack));   // 子として末尾へ
            Assert.Equal((stack, 1), doc.DefaultPlacement(text));    // テキストは子を持てない → 直後の兄弟
            Assert.Equal((root, 2), doc.DefaultPlacement(scrolled)); // 兄弟も満杯 → ルートへ
            Assert.Equal((root, 2), doc.DefaultPlacement(null));
        }

        [Fact]
        public void StructureChanged_FocusesTheEditedNode_AndItsParentOnUndo()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            var changes = new List<UiStructureChange>();
            doc.StructureChanged += changes.Add;

            UiWidgetNode text = doc.Insert("UiTextBlock", root, 0)!;
            undo.Undo();

            Assert.Equal(new[] { (text, UndoOrigin.Edit), (root, UndoOrigin.Undo) },
                changes.Select(c => (c.Focus!, c.Origin)));
        }

        [Fact]
        public void Catalog_ParsesNativeAnswers()
        {
            IUiWidgetCatalog catalog = UiLayoutTestFixture.Catalog();
            Assert.Null(catalog.Error);

            UiWidgetDescriptor grid = catalog.Find("UiGrid")!;
            Assert.Equal("Layout", grid.PaletteCategory);
            Assert.Equal("Grid", grid.PaletteName);
            Assert.Null(grid.MaxChildren);
            Assert.Contains("gridRowSpan", grid.SlotFields);

            UiWidgetDescriptor scroll = catalog.Find("UiScrollBox")!;
            Assert.True(scroll.CanTakeChildren(0));
            Assert.False(scroll.CanTakeChildren(1));
            Assert.False(catalog.Find("UiTextBlock")!.AcceptsChildren);
            Assert.Null(catalog.Find("UiMenuItem")!.PalettePath); // パレット外(マークアップには書ける)
        }

        [Fact]
        public void Catalog_RejectsOtherVersionsAndMalformedJson()
        {
            Assert.NotNull(UiWidgetCatalog.Parse("{\"version\":2,\"widgets\":[]}").Error);
            Assert.NotNull(UiWidgetCatalog.Parse("{ broken").Error);
            Assert.Empty(UiWidgetCatalog.Parse("{ broken").Widgets);
        }

        private static (float X, float Y) OffsetOf(UiWidgetNode node)
        {
            var offset = (StructValue)((StructValue)node.Properties.Fields["_layoutParams"]).Fields["anchorOffset"];
            return ((float)((ScalarValue)offset.Fields["_x"]).AsDouble(), (float)((ScalarValue)offset.Fields["_y"]).AsDouble());
        }

        [Fact]
        public void SetAnchorOffset_WritesTheExistingSlots_AsOneUndoEntry()
        {
            // プレビューでのドラッグ移動の確定。詳細パネルが掴むスロットをそのまま書き換える(差し替えない)。
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode button = doc.Insert("UiButton", root, 0)!;
            var slot = (ScalarValue)((StructValue)((StructValue)button.Properties.Fields["_layoutParams"]).Fields["anchorOffset"]).Fields["_x"];
            int before = undo.History.Count;

            Assert.True(doc.CanOffset(button));
            Assert.True(doc.SetAnchorOffset(button, 120, 40));
            Assert.Equal((120f, 40f), OffsetOf(button));
            Assert.Same(slot, ((StructValue)((StructValue)button.Properties.Fields["_layoutParams"]).Fields["anchorOffset"]).Fields["_x"]);
            Assert.Equal(before + 1, undo.History.Count);

            Assert.False(doc.SetAnchorOffset(button, 120, 40)); // 同じ値は履歴を汚さない
            undo.Undo();
            Assert.Equal((0f, 0f), OffsetOf(button));
            undo.Redo();
            Assert.Equal((120f, 40f), OffsetOf(button));
        }

        [Fact]
        public void SetAnchorOffset_IsRejected_WhenTheParentDoesNotReadIt()
        {
            UiLayoutDocument doc = NewDocument(out UiWidgetNode root, out UndoRedoHistory undo);
            UiWidgetNode stack = doc.Insert("UiStackPanel", root, 0)!;
            UiWidgetNode text = doc.Insert("UiTextBlock", stack, 0)!;
            int before = undo.History.Count;

            Assert.False(doc.CanOffset(text));        // StackPanel は位置を持たせない
            Assert.False(doc.CanOffset(root));        // ルートは親が無い
            Assert.False(doc.SetAnchorOffset(text, 10, 10));
            Assert.Equal(before, undo.History.Count);
        }
    }
}
