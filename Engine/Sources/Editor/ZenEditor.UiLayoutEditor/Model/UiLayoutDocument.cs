using System;
using ZenEditor.Reflection;
using ZenEditor.UiLayout;
using ZenEditor.UndoRedo;

namespace ZenEditor.UiLayoutEditor.Model
{
    /// <summary>ドロップ先の行に対する位置(行の前 / 子として / 行の後)。</summary>
    public enum UiDropPosition
    {
        Before,
        Inside,
        After,
    }

    /// <summary>構造編集の結果、選択を移すべきノード(<see cref="UiLayoutDocument.StructureChanged"/>)。</summary>
    public sealed record UiStructureChange(UiWidgetNode? Focus, UndoOrigin Origin);

    /// <summary>
    /// UI レイアウトの構造編集(挿入・移動・削除・複製)と、その可否判定。UI 非依存。
    ///
    /// <list type="bullet">
    ///   <item>可否はネイティブのウィジェット作法(<see cref="IUiWidgetCatalog"/>: 子の数)だけで決める。
    ///   C# 側に「どの型が子を持てるか」の表は作らない。</item>
    ///   <item>Undo は<b>ノードの同一性を保つ</b>。詳細パネルのプロパティ Undo はノードの <see cref="StructValue"/>
    ///   のスロットを掴んでいるので、構造の Undo でノードを作り直すと、そちらが壊れる。</item>
    /// </list>
    /// </summary>
    public sealed class UiLayoutDocument
    {
        public UiLayoutDocument(UiWidgetNode root, TypeRegistry registry, IUiWidgetCatalog catalog, IUndoRedo undo)
        {
            Root = root;
            Registry = registry;
            Catalog = catalog;
            Undo = undo;
        }

        public UiWidgetNode Root { get; }

        public TypeRegistry Registry { get; }

        public IUiWidgetCatalog Catalog { get; }

        public IUndoRedo Undo { get; }

        /// <summary>構造が変わった(編集・Undo・Redo のいずれでも、履歴の記録後に 1 回)。</summary>
        public event Action<UiStructureChange>? StructureChanged;

        /// <summary>
        /// 子コレクションを書き換えている最中か。表示側(TreeDataGrid)はこの間の通知で自分の選択を動かすが、
        /// それに反応して選択を同期し直すと通知中の購読変更になる。確定した選択は <see cref="StructureChanged"/> で届く。
        /// </summary>
        public bool IsMutating { get; private set; }

        /// <summary>親が anchorOffset を読むか(= キャンバス上のドラッグで位置を動かせるか)。</summary>
        public bool CanOffset(UiWidgetNode node) =>
            node.Parent is { } parent && Describe(parent)?.SlotFields.Contains(AnchorOffsetField) == true;

        /// <summary>
        /// 子の配置パラメータ anchorOffset を書く(プレビューでのドラッグ移動の確定。UiLayoutEditor.md P3)。1 回 = Undo 1 件。
        /// 値は既存のスロットへ書く(詳細パネルはスロットを掴んでいるので、差し替えると表示が古い値のままになる)。
        /// </summary>
        public bool SetAnchorOffset(UiWidgetNode node, float x, float y)
        {
            if (!CanOffset(node) || !float.IsFinite(x) || !float.IsFinite(y)
                || node.Properties.Field(LayoutParamsField) is not StructValue layout
                || layout.Field(AnchorOffsetField) is not StructValue offset
                || offset.Field("_x") is not ScalarValue sx || offset.Field("_y") is not ScalarValue sy)
            {
                return false;
            }
            float oldX = (float)sx.AsDouble();
            float oldY = (float)sy.AsDouble();
            if (oldX == x && oldY == y)
            {
                return false;
            }
            Undo.Execute(new OffsetChange($"Move {node.Type.Name}", sx, sy, (oldX, oldY), (x, y)));
            return true;
        }

        private const string LayoutParamsField = "_layoutParams";
        private const string AnchorOffsetField = "anchorOffset";

        private void Mutate(Action change)
        {
            bool outer = !IsMutating;
            IsMutating = true;
            try
            {
                change();
            }
            finally
            {
                if (outer)
                {
                    IsMutating = false;
                }
            }
        }

        public UiWidgetDescriptor? Describe(UiWidgetNode node) => Catalog.Find(node.Type.Name);

        /// <summary><paramref name="parent"/> にあと <paramref name="additional"/> 個の子を置けるか。</summary>
        public bool CanContain(UiWidgetNode parent, int additional = 1) =>
            Describe(parent) is { } descriptor && descriptor.CanTakeChildren(parent.Children.Count, additional);

        /// <summary>
        /// 行 <paramref name="target"/> の <paramref name="position"/> に新しい子を置くときの (親, 挿入位置)。置けなければ null。
        /// <paramref name="moving"/> を渡すと「そのノードの移動」として判定する(同じ親の中の並べ替えは子の数を増やさない)。
        /// </summary>
        public (UiWidgetNode Parent, int Index)? ResolveDrop(
            UiWidgetNode target, UiDropPosition position, UiWidgetNode? moving = null)
        {
            UiWidgetNode? parent = position == UiDropPosition.Inside ? target : target.Parent;
            if (parent == null)
            {
                return null; // ルートの前後には置けない(ルートは 1 つ)
            }
            if (moving != null && (moving.Parent == null || moving.IsSelfOrAncestorOf(parent)))
            {
                return null; // ルートは動かせない / 自分の中へは入れない
            }
            int additional = moving != null && ReferenceEquals(moving.Parent, parent) ? 0 : 1;
            if (!CanContain(parent, additional))
            {
                return null;
            }
            int index = position switch
            {
                UiDropPosition.Inside => parent.Children.Count,
                UiDropPosition.Before => target.IndexInParent,
                _ => target.IndexInParent + 1,
            };
            return (parent, index);
        }

        /// <summary>
        /// パレットのダブルクリック等、位置を指定しない追加の置き場所: 選択ノードの子 → 入らなければ直後の兄弟 → ルートの子。
        /// </summary>
        public (UiWidgetNode Parent, int Index)? DefaultPlacement(UiWidgetNode? selected)
        {
            UiWidgetNode anchor = selected ?? Root;
            return ResolveDrop(anchor, UiDropPosition.Inside)
                ?? ResolveDrop(anchor, UiDropPosition.After)
                ?? (ReferenceEquals(anchor, Root) ? null : ResolveDrop(Root, UiDropPosition.Inside));
        }

        /// <summary>型 <paramref name="typeName"/> のウィジェットをスキーマ既定値で作って挿入する。置けなければ null。</summary>
        public UiWidgetNode? Insert(string typeName, UiWidgetNode parent, int index)
        {
            if (Registry.FindClass(typeName) is not { } cls || !CanContain(parent))
            {
                return null;
            }
            // 初期値は C++ が答える: パレット用の初期値(ApplyDesignerDefaults を適用したテンプレート)があればそれ、
            // 無ければ C++ の初期化子(スキーマ既定)。エディタ側に「もう一つの既定値」を作らない。
            StructValue values = DefaultValues.ForClass(Registry, cls);
            if (Catalog.Find(typeName)?.TemplateMarkup is { } template
                && UiLayoutJson.Parse(template, Registry, out _) is { } designed && ReferenceEquals(designed.Type, cls))
            {
                values = designed.Properties;
            }
            var node = new UiWidgetNode(cls, values);
            Undo.Execute(new InsertChange(this, $"Add {typeName}", parent, node, index));
            return node;
        }

        /// <summary><paramref name="node"/> を <paramref name="newParent"/> の <paramref name="index"/>(移動前の並びでの挿入位置)へ移す。</summary>
        public bool Move(UiWidgetNode node, UiWidgetNode newParent, int index)
        {
            if (node.Parent is not { } oldParent || node.IsSelfOrAncestorOf(newParent))
            {
                return false;
            }
            if (!ReferenceEquals(oldParent, newParent) && !CanContain(newParent))
            {
                return false;
            }
            int oldIndex = node.IndexInParent;
            // 同じ親の中で後ろへ動かすときは、自分が抜けた分だけ位置が詰まる。
            int finalIndex = ReferenceEquals(oldParent, newParent) && oldIndex < index ? index - 1 : index;
            finalIndex = Math.Clamp(finalIndex, 0, newParent.Children.Count - (ReferenceEquals(oldParent, newParent) ? 1 : 0));
            if (ReferenceEquals(oldParent, newParent) && finalIndex == oldIndex)
            {
                return false; // 変化なし(履歴を汚さない)
            }
            Undo.Execute(new MoveChange(this, $"Move {node.Type.Name}", node, oldParent, oldIndex, newParent, finalIndex));
            return true;
        }

        /// <summary>兄弟の中で 1 つ前 / 後ろへ。</summary>
        public bool MoveBy(UiWidgetNode node, int delta)
        {
            if (node.Parent is not { } parent)
            {
                return false;
            }
            int to = node.IndexInParent + delta;
            if (to < 0 || to >= parent.Children.Count)
            {
                return false;
            }
            // Move は「移動前の並びでの挿入位置」を取る: 後ろへ 1 つ = 2 つ先の前。
            return Move(node, parent, delta > 0 ? to + 1 : to);
        }

        public bool Remove(UiWidgetNode node)
        {
            if (node.Parent is not { } parent)
            {
                return false; // ルートは消せない
            }
            Undo.Execute(new RemoveChange(this, $"Delete {node.Type.Name}", parent, node, node.IndexInParent));
            return true;
        }

        /// <summary>部分木を複製して直後に置く。親に空きが無ければ null。</summary>
        public UiWidgetNode? Duplicate(UiWidgetNode node)
        {
            if (node.Parent is not { } parent || !CanContain(parent))
            {
                return null;
            }
            UiWidgetNode clone = node.DeepClone();
            Undo.Execute(new InsertChange(this, $"Duplicate {node.Type.Name}", parent, clone, node.IndexInParent + 1));
            return clone;
        }

        private void Notify(UiWidgetNode? focus, UndoOrigin origin) =>
            StructureChanged?.Invoke(new UiStructureChange(focus, origin));

        // ===== 履歴の単位(ノードの同一性を保つ) =====

        private sealed class InsertChange(
            UiLayoutDocument document, string label, UiWidgetNode parent, UiWidgetNode node, int index)
            : IUndoChange, IUndoChangeNotification
        {
            public string Label { get; } = label;
            public bool AffectsContent => true;
            public void Redo() => document.Mutate(() => parent.InsertChild(index, node));
            public void Undo() => document.Mutate(() => parent.RemoveChild(node));
            public void NotifyApplied(UndoOrigin origin) =>
                document.Notify(origin == UndoOrigin.Undo ? parent : node, origin);
        }

        private sealed class RemoveChange(
            UiLayoutDocument document, string label, UiWidgetNode parent, UiWidgetNode node, int index)
            : IUndoChange, IUndoChangeNotification
        {
            public string Label { get; } = label;
            public bool AffectsContent => true;
            public void Redo() => document.Mutate(() => parent.RemoveChild(node));
            public void Undo() => document.Mutate(() => parent.InsertChild(index, node));
            public void NotifyApplied(UndoOrigin origin) =>
                document.Notify(origin == UndoOrigin.Undo ? node : parent, origin);
        }

        private sealed class MoveChange(
            UiLayoutDocument document, string label, UiWidgetNode node,
            UiWidgetNode fromParent, int fromIndex, UiWidgetNode toParent, int toIndex)
            : IUndoChange, IUndoChangeNotification
        {
            public string Label { get; } = label;
            public bool AffectsContent => true;

            public void Redo() => document.Mutate(() =>
            {
                fromParent.RemoveChild(node);
                toParent.InsertChild(toIndex, node);
            });

            public void Undo() => document.Mutate(() =>
            {
                toParent.RemoveChild(node);
                fromParent.InsertChild(fromIndex, node);
            });

            public void NotifyApplied(UndoOrigin origin) => document.Notify(node, origin);
        }

        private sealed class OffsetChange(
            string label, ScalarValue x, ScalarValue y, (float X, float Y) from, (float X, float Y) to) : IUndoChange
        {
            public string Label { get; } = label;
            public bool AffectsContent => true;

            public void Redo()
            {
                x.Boxed = to.X;
                y.Boxed = to.Y;
            }

            public void Undo()
            {
                x.Boxed = from.X;
                y.Boxed = from.Y;
            }
        }
    }
}
