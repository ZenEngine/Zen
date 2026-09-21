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
    /// **派生個体(Prefab の中身)は複製しない**: 所有者はインスタンスの記録(拡張のブロブ)であって木ではないので、
    /// 木だけを写すと保存されない個体ができる。インスタンスの複製は拡張側の操作(未実装)。ルートが派生個体なら
    /// 丸ごと見送り、部分木の途中にある派生個体は飛ばして、その数を <see cref="Result.SkippedDerived"/> に返す。
    /// </para>
    /// </summary>
    public static class EntityDuplication
    {
        public sealed record Result(IReadOnlyList<Entity> Duplicates, int SkippedDerived);

        public static Result Duplicate(EntityDocument document, IReadOnlyList<Entity> roots, TypeRegistry registry)
        {
            int skipped = 0;
            bool Include(Entity child)
            {
                if (child.DerivedFrom == null)
                {
                    return true;
                }
                skipped++;
                return false;
            }

            var pairs = new List<(Entity Source, Entity Clone)>();
            var duplicates = new List<(Entity Source, Entity Clone)>();
            foreach (Entity root in TopMost(document, roots))
            {
                if (!Include(root))
                {
                    continue;
                }
                Entity clone = EntityCloner.Clone(
                    root, document.AllocateEntityId, document.AllocateComponentId,
                    (from, to) => pairs.Add((from, to)), Include);
                duplicates.Add((root, clone));
            }
            if (duplicates.Count == 0)
            {
                return new Result(Array.Empty<Entity>(), skipped);
            }

            // 付け替えは複製側の値だけ(原本と、集合の外の個体には触らない)。
            var remap = new SceneObjectRemap();
            foreach ((Entity from, Entity to) in pairs)
            {
                remap.Add(from, SceneObjectIdentity.Of(to), from.Components, to.Components.Select(c => c.Id.Value).ToList());
            }
            foreach ((Entity _, Entity to) in pairs)
            {
                foreach (ComponentInstance component in to.Components)
                {
                    SceneObjectRefs.Rewrite(component.Type, component.Values, registry, remap.MapOrKeep);
                }
            }

            // 1 変更 = 1 個体へ分解する(SceneSync は個体ごとに Spawn を送る。子を付けたまま 1 回で挿すと子が届かない)。
            var changes = new List<ISceneChange>();
            int inserted = 0;
            foreach ((Entity source, Entity clone) in duplicates)
            {
                EntityId parent = document.Index.ParentOf(source.Id);
                // 同じ親の下で先に挿した複製のぶん、後ろの原本の位置がずれる。
                int index = document.IndexInParent(source.Id) + 1
                    + duplicates.Take(inserted).Count(d => document.Index.ParentOf(d.Source.Id) == parent
                        && document.IndexInParent(d.Source.Id) < document.IndexInParent(source.Id));
                Flatten(clone, parent, index, changes);
                inserted++;
            }
            document.ApplyLocalChanges(changes, duplicates.Count > 1 ? $"Duplicate {duplicates.Count} Entities" : "Duplicate Entity");
            return new Result(duplicates.Select(d => d.Clone).ToList(), skipped);
        }

        private static void Flatten(Entity entity, EntityId parent, int index, List<ISceneChange> changes)
        {
            List<Entity> children = entity.Children.ToList();
            entity.Children.Clear();
            changes.Add(new CreateEntity(entity, parent, index));
            for (int i = 0; i < children.Count; i++)
            {
                Flatten(children[i], entity.Id, i, changes);
            }
        }

        /// <summary>選択のうち「選択済みの祖先を持たない」もの(親子とも選ばれていたら親だけ = 子を二重に複製しない)。</summary>
        private static List<Entity> TopMost(EntityDocument document, IReadOnlyList<Entity> entities)
        {
            var ids = entities.Select(e => e.Id).ToHashSet();
            return entities.Where(e =>
            {
                for (EntityId parent = document.Index.ParentOf(e.Id); parent.IsValid; parent = document.Index.ParentOf(parent))
                {
                    if (ids.Contains(parent))
                    {
                        return false;
                    }
                }
                return true;
            }).ToList();
        }
    }
}
