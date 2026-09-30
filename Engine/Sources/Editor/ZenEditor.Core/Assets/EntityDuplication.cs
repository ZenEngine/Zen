using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 配置済みエンティティ(部分木)の複製。複製は元の直後に並び、1 操作 = 1 Undo。
    ///
    /// <para>
    /// オブジェクト参照(<c>Docs/Design/EntityReference.md</c> §4「複製」): 新しい id を振り、**複製側の値だけ**を
    /// 付け替える。参照先が複製集合の中なら複製側の個体へ、外ならそのまま。外から原本への参照は原本を指したまま。
    /// 複数のルートをまとめて複製した場合、ルートを跨ぐ参照も複製側どうしで繋がる(付け替え表は 1 つ)。
    /// </para>
    ///
    /// <para>
    /// **派生個体(Prefab の中身)は拡張が複製する**(<see cref="EntityDocument.DuplicateFor"/>): 所有者はインスタンスの
    /// 記録(拡張のブロブ)であって木ではないので、木だけを写すと保存されない個体ができる。Prefab の配置ルートは
    /// 記録を新しいインスタンスとして写す。直置きの個体の下にある配置も同じ経路で一緒に複製する。
    /// インスタンスの**中の**個体(配置ルートでない派生個体)は単独では複製できないので見送り、その数を
    /// <see cref="Result.SkippedDerived"/> に返す。
    /// </para>
    /// </summary>
    public static class EntityDuplication
    {
        public sealed record Result(IReadOnlyList<Entity> Duplicates, int SkippedDerived);

        public static Result Duplicate(EntityDocument document, IReadOnlyList<Entity> roots, TypeRegistry registry)
        {
            int skipped = 0;
            var remap = new SceneObjectRemap();
            var clones = new List<Entity>();        // 付け替えの対象(複製側の全個体)
            var changes = new List<ISceneChange>();
            var duplicates = new List<(Entity Source, Entity Clone)>();

            // 拡張に複製を頼む(配置ルートなら変更列が返る)。返らなければ見送り。
            DuplicatedSubtree? DuplicateByExtension(Entity source, EntityId parent, int index)
            {
                DuplicatedSubtree? duplicated = document.DuplicateFor(source, parent, index);
                if (duplicated == null)
                {
                    skipped++;
                    return null;
                }
                foreach ((Entity from, Entity to) in duplicated.Pairs)
                {
                    remap.AddEntity(from, to);
                    clones.Add(to);
                }
                foreach ((ComponentInstance from, ComponentInstance to) in duplicated.ComponentPairs)
                {
                    remap.AddComponent(from, to);
                }
                return duplicated;
            }

            List<Entity> tops = document.TopMost(roots).ToList();
            foreach (Entity source in tops)
            {
                EntityId parent = document.Index.ParentOf(source.Id);
                // 同じ親の下で先に挿した複製のぶん、後ろの原本の位置がずれる。
                int index = document.IndexInParent(source.Id) + 1
                    + duplicates.Count(d => document.Index.ParentOf(d.Source.Id) == parent
                        && document.IndexInParent(d.Source.Id) < document.IndexInParent(source.Id));

                if (source.DerivedFrom != null)
                {
                    if (DuplicateByExtension(source, parent, index) is { } duplicated)
                    {
                        changes.AddRange(duplicated.Changes);
                        duplicates.Add((source, duplicated.Root));
                    }
                    continue;
                }

                // 直置きの部分木は木を写す。派生の子(Prefab の配置)は飛ばし、後で拡張に頼んで同じ位置へ挿す。
                var pairs = new List<(Entity From, Entity To)>();
                Entity clone = EntityCloner.Clone(
                    source, document.AllocateEntityId, document.AllocateComponentId,
                    (from, to) => pairs.Add((from, to)), child => child.DerivedFrom == null);
                foreach ((Entity from, Entity to) in pairs)
                {
                    // EntityCloner はコンポーネントの並びを保って複製する = 並び順が操作そのものの対応。
                    remap.Add(from, SceneObjectIdentity.Of(to), from.Components, to.Components.Select(c => c.Id.Value).ToList());
                    clones.Add(to);
                }
                Flatten(clone, parent, index, changes);
                duplicates.Add((source, clone));

                // 原本の並び順どおりに挿すため、親ごとに index の昇順で(飛ばした子の位置 = 原本での位置)。
                foreach ((Entity from, Entity to) in pairs)
                {
                    for (int i = 0; i < from.Children.Count; i++)
                    {
                        Entity child = from.Children[i];
                        if (child.DerivedFrom != null && DuplicateByExtension(child, to.Id, i) is { } nested)
                        {
                            changes.AddRange(nested.Changes);
                        }
                    }
                }
            }
            if (duplicates.Count == 0)
            {
                return new Result(Array.Empty<Entity>(), skipped);
            }

            // 付け替えは複製側の値だけ(原本と、集合の外の個体には触らない)。適用前に済ませる = 生成と同じ 1 操作。
            foreach (Entity to in clones)
            {
                foreach (ComponentInstance component in to.Components)
                {
                    SceneObjectRefs.Rewrite(component.Type, component.Values, registry, remap.MapOrKeep);
                }
            }

            document.ApplyLocalChanges(changes, duplicates.Count > 1 ? $"Duplicate {duplicates.Count} Entities" : "Duplicate Entity");
            return new Result(duplicates.Select(d => d.Clone).ToList(), skipped);
        }

        /// <summary>
        /// 部分木を「親 → 子」の順に個別の <see cref="CreateEntity"/> へ分解する(SceneSync は 1 変更 = 1 個体。
        /// 子を付けたまま 1 回で挿すと子が届かない)。拡張の複製(Prefab の配置)も同じ分解を使う。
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
