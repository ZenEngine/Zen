using System.Linq;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    public class DetailPanelTests
    {
        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Avalonia.Controls.Control? Create(PropertyHandle handle) => null;
        }

        private static (TypeRegistry reg, ZnClass cls, StructValue doc) Setup()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            return (reg, cls, doc);
        }

        [Fact]
        public void Build_ProducesCategoriesAndProperties()
        {
            var (reg, cls, doc) = Setup();

            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));

            // カテゴリ見出し行が出来ている。
            var catNames = cats.Select(c => c.Header).ToArray();
            Assert.Contains("Transform", catNames);
            Assert.Contains("Rendering", catNames);
            Assert.Contains("Lighting", catNames);
            Assert.Contains("Tags", catNames);

            // Transform 配下に RelativeLocation(struct)と Mobility(enum)。
            // ヘッダは Property.Humanize の方針どおり camel 分割しない(DisplayName 明示が無ければ名前のまま)。
            DetailRow transform = cats.First(c => c.Header == "Transform");
            Assert.Contains(transform.Children, r => r.Header == "RelativeLocation");
            Assert.Contains(transform.Children, r => r.Header == "Mobility");
        }

        [Fact]
        public void StructRow_IsExpandable_WithChildFields()
        {
            var (reg, cls, doc) = Setup();
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));

            DetailRow loc = cats.First(c => c.Header == "Transform")
                .Children.First(r => r.Header == "RelativeLocation");

            Assert.True(loc.IsExpandable);
            Assert.Equal(new[] { "X", "Y", "Z" }, loc.Children.Select(c => c.Header));
        }

        [Fact]
        public void Handle_SetWritesBackToDocument()
        {
            var (reg, cls, doc) = Setup();
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));

            DetailRow cast = cats.First(c => c.Header == "Lighting")
                .Children.First(r => r.Header == "Cast Shadow");
            cast.Handle!.SetBool(true);

            Assert.True(((ScalarValue)doc.Fields["bCastShadow"]).AsBool());
        }

        [Fact]
        public void Array_AddAndRemove_MutatesDocument()
        {
            var (reg, cls, doc) = Setup();
            ((ArrayValue)doc.Fields["ComponentTags"]).Items.Add(new ScalarValue("First"));
            int rebuilds = 0;
            var cats = DetailRowBuilder.Build(Ctx(reg, _ => rebuilds++), cls, new DocumentTarget(doc));

            DetailRow tags = cats.First(c => c.Header == "Tags").Children.First(r => r.CanAdd);
            tags.AddAction!.Invoke();
            Assert.Equal(2, ((ArrayValue)doc.Fields["ComponentTags"]).Items.Count);

            // 要素 Remove(キャプチャした index で先頭を消す)。
            tags.Children[0].RemoveAction!.Invoke();
            Assert.Single(((ArrayValue)doc.Fields["ComponentTags"]).Items);
            Assert.True(rebuilds >= 2);
        }

        [Fact]
        public void Reset_RestoresDefault()
        {
            var (reg, cls, doc) = Setup();
            doc.Fields["BoundsScale"] = new ScalarValue(7.5);
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));

            DetailRow bounds = cats.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");
            bounds.ResetAction!.Invoke();

            Assert.Equal(0, ((ScalarValue)doc.Fields["BoundsScale"]).AsDouble());
        }

        [Fact]
        public void Array_Reorder_InsertBeforeSemantics()
        {
            var (reg, cls, doc) = Setup();
            var arr = (ArrayValue)doc.Fields["ComponentTags"];
            arr.Items.Add(new ScalarValue("A"));
            arr.Items.Add(new ScalarValue("B"));
            arr.Items.Add(new ScalarValue("C"));

            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));
            DetailRow tags = cats.First(c => c.Header == "Tags").Children.First(r => r.CanAdd);

            // 先頭(A)を index 2 の手前へ → [B, A, C]
            tags.Children[0].MoveElement!.Invoke(0, 2);

            Assert.Equal(new[] { "B", "A", "C" },
                ((ArrayValue)doc.Fields["ComponentTags"]).Items.Select(i => ((ScalarValue)i).AsString()));
        }

        [Fact]
        public void IsModified_TracksValueVsDefault()
        {
            var (reg, cls, doc) = Setup();
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));
            DetailRow bounds = cats.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");

            Assert.False(bounds.IsModified);          // 既定(0)と一致
            bounds.Handle!.SetDouble(3.0);            // 編集 → Changed → 再計算
            Assert.True(bounds.IsModified);
            bounds.Handle!.SetDouble(0.0);            // 既定へ戻す
            Assert.False(bounds.IsModified);
        }

        [Fact]
        public void MultiSelect_IsModified_DetectsChangeInNonFirstTarget()
        {
            // 変更マークは「いずれかの対象が基準と異なる」。先頭対象(代表値)だけ見ていると、
            // 2 番目以降だけが変更されているとき Reset が出ない。
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue a = DefaultValues.ForClass(reg, cls);           // 既定のまま
            StructValue b = DefaultValues.ForClass(reg, cls);
            b.Fields["BoundsScale"] = new ScalarValue(9.0);             // 2 番目だけ変更

            var rows = DetailRowBuilder.Build(Ctx(reg), reg.GetAllFields(cls),
                new IPropertyTarget[] { new DocumentTarget(a), new DocumentTarget(b) });
            DetailRow bounds = rows.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");

            Assert.True(bounds.IsModified);   // 先頭は既定でも「いずれか」が違えば変更扱い
            Assert.True(bounds.CanReset);

            bounds.ResetAction!();            // Reset は全対象を基準へ戻す
            Assert.False(bounds.Handle!.HasMultipleValues());
        }

        [Fact]
        public void MultiSelect_DetectsMultipleValues_AndSetAppliesToAll()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue a = DefaultValues.ForClass(reg, cls);
            StructValue b = DefaultValues.ForClass(reg, cls);
            a.Fields["BoundsScale"] = new ScalarValue(1.0);
            b.Fields["BoundsScale"] = new ScalarValue(2.0);   // 異なる
            a.Fields["bCastShadow"] = new ScalarValue(true);
            b.Fields["bCastShadow"] = new ScalarValue(true);  // 同じ

            var rows = DetailRowBuilder.Build(Ctx(reg), reg.GetAllFields(cls), new IPropertyTarget[] { new DocumentTarget(a), new DocumentTarget(b) });
            DetailRow bounds = rows.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");
            DetailRow cast = rows.First(c => c.Header == "Lighting")
                .Children.First(r => r.Header == "Cast Shadow");

            Assert.Equal(2, bounds.Handle!.TargetCount);
            Assert.True(bounds.Handle!.HasMultipleValues());   // 割れている
            Assert.False(cast.Handle!.HasMultipleValues());    // 揃っている

            // Set は全対象へ適用され、以後は揃う。
            bounds.Handle!.SetDouble(5.0);
            Assert.Equal(5.0, ((ScalarValue)a.Fields["BoundsScale"]).AsDouble());
            Assert.Equal(5.0, ((ScalarValue)b.Fields["BoundsScale"]).AsDouble());
            Assert.False(bounds.Handle!.HasMultipleValues());
        }

        [Fact]
        public void MultiSelect_StructChild_TracksPerAxis()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue a = DefaultValues.ForClass(reg, cls);
            StructValue b = DefaultValues.ForClass(reg, cls);
            ((StructValue)a.Fields["RelativeLocation"]).Fields["X"] = new ScalarValue(1.0);
            ((StructValue)b.Fields["RelativeLocation"]).Fields["X"] = new ScalarValue(1.0); // X 同じ
            ((StructValue)a.Fields["RelativeLocation"]).Fields["Z"] = new ScalarValue(3.0);
            ((StructValue)b.Fields["RelativeLocation"]).Fields["Z"] = new ScalarValue(9.0); // Z 異なる

            var rows = DetailRowBuilder.Build(Ctx(reg), reg.GetAllFields(cls), new IPropertyTarget[] { new DocumentTarget(a), new DocumentTarget(b) });
            DetailRow loc = rows.First(c => c.Header == "Transform")
                .Children.First(r => r.Header == "RelativeLocation");

            var children = loc.Handle!.Children().ToList();
            PropertyHandle x = children.First(h => h.Desc.Name == "X");
            PropertyHandle z = children.First(h => h.Desc.Name == "Z");
            Assert.False(x.HasMultipleValues());
            Assert.True(z.HasMultipleValues());

            // X を編集 → 両ドキュメントの struct に反映。
            x.SetDouble(7.0);
            Assert.Equal(7.0, ((ScalarValue)((StructValue)a.Fields["RelativeLocation"]).Fields["X"]).AsDouble());
            Assert.Equal(7.0, ((ScalarValue)((StructValue)b.Fields["RelativeLocation"]).Fields["X"]).AsDouble());
        }

        [Fact]
        public void Undo_RestoresEditedValue_AndRedoReapplies()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            doc.Fields["BoundsScale"] = new ScalarValue(1.0);

            var undo = new UndoRedoHistory();
            var ctx = new DetailRowContext
            {
                Registry = reg,
                Editors = new NullEditors(),
                RequestRebuild = _ => { },
                Undo = undo,
            };
            var rows = DetailRowBuilder.Build(ctx, reg.GetAllFields(cls), new IPropertyTarget[] { new DocumentTarget(doc) });
            DetailRow bounds = rows.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");

            bounds.Handle!.SetDouble(5.0);
            Assert.Equal(5.0, ((ScalarValue)doc.Fields["BoundsScale"]).AsDouble());
            Assert.True(undo.CanUndo);

            undo.Undo();
            Assert.Equal(1.0, ((ScalarValue)doc.Fields["BoundsScale"]).AsDouble());

            undo.Redo();
            Assert.Equal(5.0, ((ScalarValue)doc.Fields["BoundsScale"]).AsDouble());
        }

        [Fact]
        public void UndoService_BatchCoalescesToSingleStep()
        {
            var u = new UndoRedoHistory();
            int x = 0;
            u.BeginBatch("g");
            x = 1; u.Push("", () => x = 0, () => x = 1);
            x = 2; u.Push("", () => x = 1, () => x = 2);
            u.EndBatch();

            Assert.True(u.CanUndo);
            u.Undo();              // 束ねた2手を逆順で戻す → 0
            Assert.Equal(0, x);
            Assert.False(u.CanUndo);
            u.Redo();              // まとめて再適用 → 2
            Assert.Equal(2, x);
        }

        private static DetailRowContext Ctx(TypeRegistry reg, System.Action<string?>? rebuild = null) => new()
        {
            Registry = reg,
            Editors = new NullEditors(),
            RequestRebuild = rebuild ?? (_ => { }),
        };
    }
}
