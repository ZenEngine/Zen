using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 配置済みエンティティ(部分木)の複製と、ドキュメント間の写し(コピー&ペーストの中身)。1 操作 = 1 Undo。
    ///
    /// <para>
    /// オブジェクト参照(<c>Docs/Design/EntityReference.md</c> §4「複製」「コピー&ペースト」): 新しい id を振り、**写した側の値だけ**を
    /// 付け替える。参照先が写す集合の中なら写した側の個体へ。集合の外を指す参照は、複製(同じドキュメント)ならそのまま、
    /// 別のドキュメントへの写しでは呼び出し側の規則(<c>outside</c>)に従う。原本と、外から原本への参照は変えない。
    /// 複数のルートをまとめて写した場合、ルートを跨ぐ参照も写した側どうしで繋がる(付け替え表は 1 つ)。
    /// </para>
    ///
    /// <para>
    /// **派生個体(Prefab の中身)は拡張が写す**(<see cref="EntityDocument.CopyFrom"/>): 所有者はインスタンスの
    /// 記録(拡張のブロブ)であって木ではないので、木だけを写すと保存されない個体ができる。Prefab の配置ルートは
    /// 記録を新しいインスタンスとして写す。直置きの個体の下にある配置も同じ経路で一緒に写す。
    /// インスタンスの**中の**個体(配置ルートでない派生個体)は単独では写せないので見送り、その数を
    /// <see cref="Result.SkippedDerived"/> に返す。
    /// </para>
    /// </summary>
    public static class EntityDuplication
    {
        public sealed record Result(IReadOnlyList<Entity> Duplicates, int SkippedDerived);

        /// <summary>同じドキュメントの中で複製する(各複製は原本の直後。外への参照はそのまま)。</summary>
        public static Result Duplicate(EntityDocument document, IReadOnlyList<Entity> roots, TypeRegistry registry)
        {
            var placedSources = new List<Entity>();
            (EntityId, int) PlaceAfterOriginal(Entity source)
            {
                EntityId parent = document.Index.ParentOf(source.Id);
                // 同じ親の下で先に挿した複製のぶん、後ろの原本の位置がずれる。
                int index = document.IndexInParent(source.Id) + 1
                    + placedSources.Count(s => document.Index.ParentOf(s.Id) == parent
                        && document.IndexInParent(s.Id) < document.IndexInParent(source.Id));
                placedSources.Add(source);
                return (parent, index);
            }
            return Copy(document, document.TopMost(roots).ToList(), document, registry, PlaceAfterOriginal,
                outside: reference => reference, label: count => count > 1 ? $"Duplicate {count} Entities" : "Duplicate Entity");
        }

        /// <summary>
        /// <paramref name="source"/> の部分木(<paramref name="roots"/> = 互いに祖先関係の無いルート)を <paramref name="target"/> の
        /// <paramref name="parent"/> の <paramref name="index"/> 番目から順に写す。集合の外を指す参照は <paramref name="outside"/> で
        /// 決める(そのまま / 空にする / 目印を付ける)。
        /// </summary>
        public static Result CopyInto(
            EntityDocument source, IReadOnlyList<Entity> roots, EntityDocument target, EntityId parent, int index,
            TypeRegistry registry, Func<SceneObjectRef, SceneObjectRef> outside, string label)
        {
            int placed = 0;
            return Copy(source, roots, target, registry, _ => (parent, index + placed++), outside, _ => label);
        }

        private static Result Copy(
            EntityDocument source, IReadOnlyList<Entity> tops, EntityDocument target, TypeRegistry registry,
            Func<Entity, (EntityId Parent, int Index)> place, Func<SceneObjectRef, SceneObjectRef> outside,
            Func<int, string> label)
        {
            int skipped = 0;
            var remap = new SceneObjectRemap();
            var clones = new List<Entity>();        // 付け替えの対象(直置きの部分木を写した個体。値は全部原本から来た値)
            var extensionCopies = new List<DuplicatedSubtree>(); // 拡張の写し(付け替えは拡張が値を選んで掛ける)
            var changes = new List<ISceneChange>();
            var copies = new List<Entity>();

            // 拡張に写しを頼む(配置ルートなら変更列が返る)。返らなければ見送り。
            DuplicatedSubtree? CopyByExtension(Entity entity, EntityId parent, int index)
            {
                DuplicatedSubtree? copied = target.CopyFrom(source, entity, parent, index);
                if (copied == null)
                {
                    skipped++;
                    return null;
                }
                foreach ((Entity from, Entity to) in copied.Pairs)
                {
                    remap.AddEntity(from, to);
                }
                extensionCopies.Add(copied);
                foreach ((ComponentInstance from, ComponentInstance to) in copied.ComponentPairs)
                {
                    remap.AddComponent(from, to);
                }
                return copied;
            }

            foreach (Entity entity in tops)
            {
                (EntityId parent, int index) = place(entity);
                if (entity.DerivedFrom != null)
                {
                    if (CopyByExtension(entity, parent, index) is { } copied)
                    {
                        changes.AddRange(copied.Changes);
                        copies.Add(copied.Root);
                    }
                    continue;
                }

                // 直置きの部分木は木を写す。派生の子(Prefab の配置)は飛ばし、後で拡張に頼んで同じ位置へ挿す。
                var pairs = new List<(Entity From, Entity To)>();
                Entity clone = EntityCloner.Clone(
                    entity, target.AllocateEntityId, target.AllocateComponentId,
                    (from, to) => pairs.Add((from, to)), child => child.DerivedFrom == null);
                foreach ((Entity from, Entity to) in pairs)
                {
                    // EntityCloner はコンポーネントの並びを保って複製する = 並び順が操作そのものの対応。
                    remap.Add(from, SceneObjectIdentity.Of(to), from.Components, to.Components.Select(c => c.Id.Value).ToList());
                    clones.Add(to);
                }
                Flatten(clone, parent, index, changes);
                copies.Add(clone);

                // 原本の並び順どおりに挿すため、親ごとに index の昇順で(飛ばした子の位置 = 原本での位置)。
                foreach ((Entity from, Entity to) in pairs)
                {
                    for (int i = 0; i < from.Children.Count; i++)
                    {
                        Entity child = from.Children[i];
                        if (child.DerivedFrom != null && CopyByExtension(child, to.Id, i) is { } nested)
                        {
                            changes.AddRange(nested.Changes);
                        }
                    }
                }
            }
            if (copies.Count == 0)
            {
                return new Result(Array.Empty<Entity>(), skipped);
            }

            // 付け替えは写した側の値だけ(原本と、集合の外の個体には触らない)。適用前に済ませる = 生成と同じ 1 操作。
            // 対象は**原本から来た値**だけ: 参照値は原本の identity で書かれているので、表(原本 → 写し)に載っていれば集合の中、
            // 載っていなければ集合の外。
            SceneObjectRef Map(SceneObjectRef reference) =>
                remap.TryMap(reference, out SceneObjectRef mapped) ? mapped : outside(reference);
            foreach (Entity to in clones)
            {
                foreach (ComponentInstance component in to.Components)
                {
                    SceneObjectRefs.Rewrite(component.Type, component.Values, registry, Map);
                }
            }
            foreach (DuplicatedSubtree copied in extensionCopies)
            {
                copied.RewriteReferences(Map);
            }

            target.ApplyLocalChanges(changes, label(copies.Count));
            return new Result(copies, skipped);
        }

        /// <summary>
        /// 部分木を「親 → 子」の順に個別の <see cref="CreateEntity"/> へ分解する(SceneSync は 1 変更 = 1 個体。
        /// 子を付けたまま 1 回で挿すと子が届かない)。拡張の写し(Prefab の配置)も同じ分解を使う。
        /// </summary>
        public static void Flatten(Entity entity, EntityId parent, int index, List<ISceneChange> changes)
        {
            List<Entity> children = entity.Children.ToList();
            entity.Children.Clear();
            changes.Add(new CreateEntity(entity, parent, index));
            for (int i = 0; i < children.Count; i++)
            {
                Flatten(children[i], entity.Id, i, changes);
            }
        }
    }
}
