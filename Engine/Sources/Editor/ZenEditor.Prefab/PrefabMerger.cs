using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab
{
    /// <summary>Prefab 資産を id で引く(実装はキャッシュ付き。ヘッドレステストは差し替える)。</summary>
    public interface IPrefabSource
    {
        PrefabAsset? Load(AssetId id);

        /// <summary>テンプレートが保存されたので次は読み直す(既定は no-op = キャッシュしない実装向け)。</summary>
        void Invalidate(AssetId id)
        {
        }
    }

    /// <summary>マージ(実体化)の結果。</summary>
    public sealed class PrefabMergeResult
    {
        /// <summary>インスタンスのルート(Prefab は単一ルート想定だが、複数でも壊れない)。</summary>
        public List<Entity> Roots { get; } = new();

        /// <summary>次回の再マージで**同じ id を引き継ぐ**ための対応表(TargetRef が同一性の基準)。</summary>
        public Dictionary<TargetRef, EntityId> EntityIds { get; } = new();

        public Dictionary<TargetRef, ComponentId> ComponentIds { get; } = new();

        /// <summary>この実体化が読んだ Prefab 資産(ネスト含む)。**どのテンプレートの更新が効くか**の判定に使う。</summary>
        public HashSet<AssetId> Dependencies { get; } = new();

        public List<string> Errors { get; } = new();
    }

    /// <summary>
    /// Prefab インスタンス(参照 + 疎な差分)→ 実体(派生エンティティのツリー)。
    ///
    /// <para>
    /// 同一性の基準は **<see cref="TargetRef"/> であって EntityId ではない**。再マージのときは
    /// 同じ TargetRef の派生に既存の EntityId/ComponentId を引き継ぐ —— 毎回採番し直すと、テンプレート
    /// 更新の伝播のたびに差分が全 delete/create になり、SceneSync も選択も Outliner の展開も churn する。
    /// </para>
    ///
    /// <para>適用順は **テンプレート → ネストの解決 → この instance の上書き**(値 → 構造)。</para>
    /// </summary>
    public sealed class PrefabMerger
    {
        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;

        public PrefabMerger(IPrefabSource source, EntityFactory entities)
        {
            _source = source;
            _entities = entities;
        }

        private TypeRegistry Registry => _entities.Registry;

        public PrefabMergeResult Materialize(
            PrefabInstanceRecord instance,
            Func<EntityId> allocateEntityId,
            Func<ComponentId> allocateComponentId,
            IReadOnlyDictionary<TargetRef, EntityId>? previousEntities = null,
            IReadOnlyDictionary<TargetRef, ComponentId>? previousComponents = null)
        {
            var result = new PrefabMergeResult();
            var context = new Context(result, allocateEntityId, allocateComponentId,
                previousEntities, previousComponents)
            {
                // 派生の所属は常に**最外のインスタンス**(ネストの中身も、レベルから見ればこの 1 個の持ち物)。
                OwnerInstanceId = instance.InstanceId,
            };

            result.Roots.AddRange(Expand(instance, prefix: default, context, new List<AssetId>()));
            return result;
        }

        private sealed class Context
        {
            public Context(
                PrefabMergeResult result,
                Func<EntityId> allocateEntityId,
                Func<ComponentId> allocateComponentId,
                IReadOnlyDictionary<TargetRef, EntityId>? previousEntities,
                IReadOnlyDictionary<TargetRef, ComponentId>? previousComponents)
            {
                Result = result;
                AllocateEntityId = allocateEntityId;
                AllocateComponentId = allocateComponentId;
                PreviousEntities = previousEntities;
                PreviousComponents = previousComponents;
            }

            public PrefabMergeResult Result { get; }
            public Func<EntityId> AllocateEntityId { get; }
            public Func<ComponentId> AllocateComponentId { get; }
            public IReadOnlyDictionary<TargetRef, EntityId>? PreviousEntities { get; }
            public IReadOnlyDictionary<TargetRef, ComponentId>? PreviousComponents { get; }

            /// <summary>この実体化の中で TargetRef → 実体を引く(上書きの宛先解決に使う)。</summary>
            public Dictionary<TargetRef, Entity> Entities { get; } = new();

            public Dictionary<TargetRef, ComponentInstance> Components { get; } = new();

            /// <summary>この派生に付けるマーカ(所属インスタンスは常に**最外の**インスタンス)。</summary>
            public ulong OwnerInstanceId { get; init; }
        }

        /// <summary>
        /// 1 インスタンス(= 1 Prefab 資産)を展開し、そのルート群を返す。ネストは再帰。
        /// <paramref name="prefix"/> はこの prefab の中身に付くパスの接頭辞(ネストの深さぶん伸びる)。
        /// </summary>
        private List<Entity> Expand(
            PrefabInstanceRecord instance, TargetRef prefix, Context context, List<AssetId> stack)
        {
            var localRoots = new List<Entity>();
            if (stack.Contains(instance.Prefab))
            {
                context.Result.Errors.Add(
                    $"Prefab の循環参照を検出しました({instance.Prefab})。この階層は展開しません。");
                return localRoots;
            }
            if (_source.Load(instance.Prefab) is not { } prefab)
            {
                context.Result.Errors.Add($"Prefab を読み込めません({instance.Prefab})。");
                return localRoots;
            }
            stack.Add(instance.Prefab);
            context.Result.Dependencies.Add(instance.Prefab);

            // ① テンプレートのエンティティツリー(prefab の永続 DTO)を派生として実体化する。
            foreach (EntityRecord record in prefab.Persisted)
            {
                localRoots.Add(Hydrate(record, prefix, context));
            }
            // インスタンスのルートは Type 表示を "Prefab" にする(アウトライナーで一目で分かるように。
            // 子孫は通常どおりコンポーネント由来の TypeLabel。ネストのルートも自分の再帰で付く)。
            foreach (Entity root in localRoots)
            {
                root.TypeLabel = "Prefab";
            }

            // ② ネスト(prefab の中の prefab)。中身のパスは <この instance の local id>/... と伸びる。
            foreach (PrefabInstanceRecord nested in ReadNested(prefab))
            {
                List<Entity> nestedRoots = Expand(nested, prefix.Descend(nested.InstanceId), context, stack);

                // ネストの親は **この prefab の中の話**(prefab-local id)なので、prefix を付けて解決する。
                TargetRef? parentTarget = nested.Parent.Kind switch
                {
                    AnchorKind.Persisted => prefix.Descend(nested.Parent.PersistedEntityId),
                    AnchorKind.Target => Compose(prefix, nested.Parent.Target),
                    _ => null,
                };
                foreach (Entity nestedRoot in nestedRoots)
                {
                    if (parentTarget is { } target && context.Entities.TryGetValue(target, out Entity? owner))
                    {
                        owner.Children.Insert(
                            Math.Clamp(nested.Index, 0, owner.Children.Count), nestedRoot);
                    }
                    else
                    {
                        localRoots.Add(nestedRoot);
                    }
                }
            }

            // ③ この instance の上書き(値 → 構造)。ネストの内側にも TargetRef で届く。
            ApplyOverrides(instance, context, localRoots);

            stack.RemoveAt(stack.Count - 1);
            return localRoots;
        }

        private static TargetRef Compose(TargetRef prefix, TargetRef relative) =>
            string.IsNullOrEmpty(prefix.Path)
                ? relative
                : new TargetRef($"{prefix.Path}/{relative.Path}", relative.ComponentLocalId);

        /// <summary>Prefab 資産が持つネストされたインスタンス(レベルと同じ拡張ブロブに載っている)。</summary>
        private static IEnumerable<PrefabInstanceRecord> ReadNested(PrefabAsset prefab) =>
            PrefabLevelExtension.Read(prefab).Instances;

        private Entity Hydrate(EntityRecord record, TargetRef prefix, Context context)
        {
            TargetRef target = prefix.Descend(record.Id);
            var entity = new Entity(record.Name)
            {
                Id = context.PreviousEntities != null && context.PreviousEntities.TryGetValue(target, out EntityId previous)
                    ? previous                       // 再マージ: 同じ TargetRef には同じ id(churn を出さない)
                    : context.AllocateEntityId(),
                DerivedFrom = new PrefabLink(context.OwnerInstanceId, target),
            };
            context.Entities[target] = entity;
            context.Result.EntityIds[target] = entity.Id;

            foreach (ComponentRecord componentRecord in record.Components)
            {
                if (_entities.CreateComponent(componentRecord.TypeName) is not { } component)
                {
                    continue; // 未知型はテンプレート側と同じく skip(落とさない)
                }
                TargetRef componentTarget = target.Component(componentRecord.Id);
                component.Id = context.PreviousComponents != null
                    && context.PreviousComponents.TryGetValue(componentTarget, out ComponentId previousComponent)
                        ? previousComponent
                        : context.AllocateComponentId();
                component.DerivedFrom = new PrefabLink(context.OwnerInstanceId, componentTarget);
                try
                {
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, Registry);
                }
                catch
                {
                    // 壊れた fields は既定値のまま(テンプレート側の Hydrate と同じ寛容さ)
                }
                entity.AddComponent(component);
                context.Components[componentTarget] = component;
                context.Result.ComponentIds[componentTarget] = component.Id;
            }

            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(Hydrate(child, prefix, context));
            }
            return entity;
        }

        private void ApplyOverrides(PrefabInstanceRecord instance, Context context, List<Entity> localRoots)
        {
            // 値の上書き(葉の粒度)。
            foreach (PropertyOverrideRecord over in instance.Properties)
            {
                if (!context.Components.TryGetValue(over.Target, out ComponentInstance? component))
                {
                    continue; // テンプレートから消えた宛先 —— 上書きは黙って落ちる(Unity と同じ)
                }
                FieldPath.TryApply(Registry, component.Type, component.Values, over.Field, over.ValueJson);
            }

            // 構造: 削除(コンポーネント → エンティティ)。
            foreach (TargetPathRecord removed in instance.RemovedComponents)
            {
                TargetRef target = removed.ToTarget();
                if (context.Components.TryGetValue(target, out ComponentInstance? component)
                    && context.Entities.TryGetValue(target.Owner(), out Entity? owner))
                {
                    owner.RemoveComponent(component);
                    context.Components.Remove(target);
                    context.Result.ComponentIds.Remove(target);
                }
            }
            foreach (TargetPathRecord removed in instance.RemovedEntities)
            {
                TargetRef target = removed.ToTarget();
                if (!context.Entities.TryGetValue(target, out Entity? entity))
                {
                    continue;
                }
                Detach(entity, context, localRoots);
            }

            // 構造: 追加(インスタンス側で足したもの。これらは**派生ではない** = ブロブが正本)。
            foreach (AddedComponentRecord added in instance.AddedComponents)
            {
                if (!context.Entities.TryGetValue(new TargetRef(added.Path), out Entity? owner)
                    || _entities.CreateComponent(added.Component.TypeName) is not { } component)
                {
                    continue;
                }
                component.Id = new ComponentId(added.Component.Id);
                try
                {
                    StructValueTaggedCodec.Decode(added.Component.Fields, component.Type, component.Values, Registry);
                }
                catch
                {
                    // 既定値のまま
                }
                owner.AddComponent(component);
            }
            foreach (AddedEntityRecord added in instance.AddedEntities)
            {
                Entity entity = HydrateAdded(added.Entity);
                if (!string.IsNullOrEmpty(added.ParentPath)
                    && context.Entities.TryGetValue(new TargetRef(added.ParentPath), out Entity? parent))
                {
                    parent.Children.Insert(Math.Clamp(added.Index, 0, parent.Children.Count), entity);
                }
                else
                {
                    localRoots.Insert(Math.Clamp(added.Index, 0, localRoots.Count), entity);
                }
            }
        }

        // 追加エンティティは派生ではない(DerivedFrom を立てない)。id はブロブに焼かれた値をそのまま使う。
        private Entity HydrateAdded(EntityRecord record)
        {
            var entity = new Entity(record.Name) { Id = new EntityId(record.Id) };
            foreach (ComponentRecord componentRecord in record.Components)
            {
                if (_entities.CreateComponent(componentRecord.TypeName) is not { } component)
                {
                    continue;
                }
                component.Id = new ComponentId(componentRecord.Id);
                try
                {
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, Registry);
                }
                catch
                {
                    // 既定値のまま
                }
                entity.AddComponent(component);
            }
            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(HydrateAdded(child));
            }
            return entity;
        }

        private static void Detach(Entity entity, Context context, List<Entity> localRoots)
        {
            if (localRoots.Remove(entity))
            {
                return;
            }
            foreach (Entity candidate in context.Entities.Values)
            {
                if (candidate.Children.Remove(entity))
                {
                    return;
                }
            }
        }
    }
}
