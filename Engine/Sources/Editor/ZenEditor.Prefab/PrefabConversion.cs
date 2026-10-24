using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// 配置済みの部分木 → Prefab(テンプレート化 + 元の場所をインスタンスへ置換)の中核。アセットの書き出しは
    /// 呼び出し側(<c>EntityToPrefabDropHandler</c>)。ここはモデルの操作だけを持つ = ヘッドレスで検証できる。
    ///
    /// <para>
    /// オブジェクト参照の扱い(<c>Docs/Design/EntityReference.md</c> §4「Prefab 化」・第 1 段階):
    /// 集合の**中**を指す参照 → テンプレートのスコープへ / 集合の**外へ**の参照 → テンプレートには保存できないので
    /// インスタンスの上書きとして残す / 集合の**外から**元の個体を指す参照 → インスタンスの中の個体へ付け替える。
    /// 置換と付け替えは 1 つの Undo 単位。
    /// </para>
    /// </summary>
    public static class PrefabConversion
    {
        /// <summary><see cref="BuildTemplate"/> の結果(<see cref="ReplaceWithInstance"/> へ渡す)。</summary>
        public sealed class Plan
        {
            internal Plan(Entity source, Entity template)
            {
                Source = source;
                Template = template;
            }

            /// <summary>Prefab 化する元の部分木のルート。</summary>
            public Entity Source { get; }

            /// <summary>テンプレートのルート(id は 1 から振り直し済み・参照はテンプレートのスコープへ書き換え済み)。</summary>
            public Entity Template { get; }

            internal List<(Entity Source, Entity Clone)> Clones { get; } = new();

            /// <summary>集合の外を指す参照を持っていたコンポーネント(インスタンスの上書きとして戻す対象)。</summary>
            internal List<(Entity Clone, int ComponentIndex, ComponentInstance Original)> PointsOutside { get; } = new();
        }

        /// <summary>
        /// 部分木を複製してテンプレートにする(id は prefab の中で 1 から振り直す)。テンプレートの中の参照値は
        /// テンプレートのスコープで書く: 集合の中 → 新しい id、集合の外 → 外す(スコープの外は保存できない)。
        /// ドキュメントには触らない。
        /// </summary>
        public static Plan BuildTemplate(Entity source, TypeRegistry registry)
        {
            ulong nextEntity = 0;
            ulong nextComponent = 0;
            var clones = new List<(Entity Source, Entity Clone)>();
            Entity template = EntityCloner.Clone(
                source,
                () => new EntityId(++nextEntity),
                () => new ComponentId(++nextComponent),
                (from, to) => clones.Add((from, to)));

            var plan = new Plan(source, template);
            plan.Clones.AddRange(clones);

            var toTemplate = new SceneObjectRemap();
            foreach ((Entity from, Entity to) in clones)
            {
                toTemplate.Add(from, SceneObjectIdentity.Of(to), from.Components, ComponentIds(to));
            }
            foreach ((Entity from, Entity to) in clones)
            {
                for (int i = 0; i < from.Components.Count && i < to.Components.Count; i++)
                {
                    if (toTemplate.HasUnmapped(from.Components[i], registry))
                    {
                        plan.PointsOutside.Add((to, i, from.Components[i]));
                    }
                    SceneObjectRefs.Rewrite(to.Components[i].Type, to.Components[i].Values, registry, toTemplate.MapOrClear);
                }
            }
            return plan;
        }

        /// <summary>
        /// 元の部分木を、書き出し済みの Prefab のインスタンスへ置き換える。削除・インスタンス化・参照の付け替えを
        /// **1 つの Undo 単位**にする(途中の状態へ戻れると参照が切れたまま残る)。戻り値 = インスタンスのルート。
        /// 付け替えが届くのは編集中のドキュメントの中だけ(別のドキュメントからの参照は Missing になる)。
        /// </summary>
        public static Entity? ReplaceWithInstance(
            EntityDocument document, PrefabLevelExtension prefabs, Plan plan, AssetId prefabAsset, TypeRegistry registry)
        {
            Entity source = plan.Source;
            EntityId parent = document.Index.ParentOf(source.Id);
            IList<Entity> siblings = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                ? parentEntity.Children
                : document.Asset.Entities;
            int index = siblings.IndexOf(source);

            using IDisposable undoScope = document.Undo.BeginScope("Create Prefab");
            document.ApplyLocalChange(new DeleteEntity(source.Id));
            Entity? instanceRoot = prefabs.Instantiate(document, prefabAsset, parent, index < 0 ? siblings.Count : index);
            if (instanceRoot?.DerivedFrom is not PrefabLink link)
            {
                return instanceRoot; // 実体化できなかった = 付け替える相手が居ない
            }

            // 旧個体 → 新しいインスタンスの中の個体(ドキュメントのスコープ = [InstanceId] + テンプレートの id)。
            var instanceScope = new[] { link.InstanceId };
            var toInstance = new SceneObjectRemap();
            foreach ((Entity from, Entity to) in plan.Clones)
            {
                toInstance.Add(from, SceneObjectIdentity.Of(to).Prepend(instanceScope), from.Components, ComponentIds(to));
            }

            // 集合の外を指していた値を、インスタンスの上書きとして戻す(派生個体の値を書き換える = 保存時に上書きになる)。
            // 集合の中を指していた値はテンプレート由来(インスタンス化で連鎖が前置済み)と同じ値になる。
            var objects = new SceneObjectIndex(document);
            foreach ((Entity clone, int componentIndex, ComponentInstance original) in plan.PointsOutside)
            {
                SceneObjectRef derivedRef = SceneObjectIdentity.Of(clone.Components[componentIndex]).Prepend(instanceScope);
                (Entity? derivedEntity, ComponentInstance? derivedComponent) = objects.Resolve(derivedRef);
                if (derivedEntity == null || derivedComponent == null)
                {
                    continue;
                }
                var values = (StructValue)original.Values.Clone();
                SceneObjectRefs.Rewrite(original.Type, values, registry, toInstance.MapOrKeep);
                document.ApplyLocalChange(new SetComponentValuesChange(derivedEntity.Id, derivedComponent, values));
            }

            // 集合の外から元の個体を指していた参照を、インスタンスの中の個体へ付け替える(やらないと全部 Missing になる)。
            toInstance.RewriteDocument(document, registry);
            return instanceRoot;
        }

        private static List<ulong> ComponentIds(Entity entity) => entity.Components.Select(c => c.Id.Value).ToList();
    }
}
