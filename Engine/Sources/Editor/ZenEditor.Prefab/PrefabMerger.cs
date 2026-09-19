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
        /// <summary>移行で生やした MeshCollider の派生 local id に立てるビット(record id と衝突しない)。</summary>
        private const ulong kMigratedComponentBit = 1UL << 62;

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

        /// <summary>
        /// レベル(<see cref="EntityAsset"/> = 永続 DTO + 配置済み Prefab インスタンス)を **cook 用に**実体化する。
        /// レベル自身のエンティティを prefix 無しで hydrate し、配置された Prefab インスタンスは
        /// <see cref="Materialize"/> と同じ経路(ネスト展開 + 上書き適用)で展開して親へ差し込む。
        /// 結果は「ネストも上書きも解決済みのフラットなツリー群」で、Prefab の cook とまったく同じ形。
        /// </summary>
        public PrefabMergeResult MaterializeLevel(
            EntityAsset level,
            Func<EntityId> allocateEntityId,
            Func<ComponentId> allocateComponentId)
        {
            var result = new PrefabMergeResult();
            var context = new Context(result, allocateEntityId, allocateComponentId, null, null)
            {
                OwnerInstanceId = 0, // レベル直下 = どのインスタンスにも属さない(cook では DerivedFrom は使わない)
            };
            var roots = new List<Entity>();
            foreach (EntityRecord record in level.Persisted)
            {
                roots.Add(Hydrate(record, prefix: default, context));
            }
            ExpandNestedInto(PrefabLevelExtension.Read(level).Instances, prefix: default, context, new List<AssetId>(), roots);
            result.Roots.AddRange(roots);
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
            ExpandNestedInto(ReadNested(prefab), prefix, context, stack, localRoots);

            // ③ この instance の上書き(値 → 構造)。ネストの内側にも TargetRef で届く。
            ApplyOverrides(instance, context, localRoots);

            stack.RemoveAt(stack.Count - 1);
            return localRoots;
        }

        /// <summary>
        /// 配置された Prefab インスタンス群を展開し、親アンカーが解決できれば <paramref name="context"/> 内の
        /// 親の子へ差し込み、できなければ <paramref name="localRoots"/> のルートに積む。
        /// Prefab のネスト(<see cref="Expand"/>)とレベル直下の配置(<see cref="MaterializeLevel"/>)で共通。
        /// </summary>
        private void ExpandNestedInto(
            IEnumerable<PrefabInstanceRecord> instances, TargetRef prefix, Context context,
            List<AssetId> stack, List<Entity> localRoots)
        {
            foreach (PrefabInstanceRecord nested in instances)
            {
                List<Entity> nestedRoots = Expand(nested, prefix.Descend(nested.InstanceId), context, stack);

                // ネストの親は **この asset の中の話**(asset-local id)なので、prefix を付けて解決する。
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

            bool legacyCollision = false;
            ulong legacyStaticMeshId = 0;
            foreach (ComponentRecord componentRecord in record.Components)
            {
                // 旧 StaticMeshComponent._collisionEnabled(Collision.md §3-6)。true なら後段で MeshCollider を生やす。
                IReadOnlySet<string>? tolerate = null;
                if (LegacyCollisionMigration.TryReadLegacyFlag(componentRecord, out bool enabled))
                {
                    legacyCollision = enabled;
                    legacyStaticMeshId = componentRecord.Id;
                    tolerate = LegacyCollisionMigration.TolerantFields;
                }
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
                    StructValueTaggedCodec.Decode(componentRecord.Fields, component.Type, component.Values, Registry, tolerate);
                }
                catch
                {
                    // 壊れた fields は既定値のまま(テンプレート側の Hydrate と同じ寛容さ)
                }
                entity.AddComponent(component);
                context.Components[componentTarget] = component;
                context.Result.ComponentIds[componentTarget] = component.Id;
            }
            if (legacyCollision && LegacyCollisionMigration.SynthesizeMeshCollider(entity, _entities) is { } synthesized)
            {
                // テンプレートが未保存(旧フィールドのまま)の間の派生 id。テンプレート側の再保存後は本物の
                // record id になり、この派生 id は使われなくなる(上書きの宛先はマージ時にエンティティ内の
                // MeshCollider を型で探して付け直すので、id の違いは問題にならない。ApplyOverrides 参照)。
                TargetRef syntheticTarget = target.Component(legacyStaticMeshId | kMigratedComponentBit);
                synthesized.Id = context.PreviousComponents != null
                    && context.PreviousComponents.TryGetValue(syntheticTarget, out ComponentId previousSynthetic)
                        ? previousSynthetic
                        : context.AllocateComponentId();
                synthesized.DerivedFrom = new PrefabLink(context.OwnerInstanceId, syntheticTarget);
                context.Components[syntheticTarget] = synthesized;
                context.Result.ComponentIds[syntheticTarget] = synthesized.Id;
            }

            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(Hydrate(child, prefix, context));
            }
            return entity;
        }

        /// <summary>
        /// 旧 <c>StaticMeshComponent._collisionEnabled</c> への上書きを現行形へ読み替える(Collision.md §3-6)。
        /// false 上書き → 同エンティティの MeshCollider に <c>_mode = None</c> の上書き(record も書き換え=再保存で確定)。
        /// true 上書き(テンプレートが false だった)→ MeshCollider をインスタンス側で追加(AddedComponents)。
        /// 宛先が無い/不定の場合は record を落とす(旧挙動との差は出ないので警告のみ)。
        /// </summary>
        private void MigrateLegacyCollisionOverrides(PrefabInstanceRecord instance, Context context)
        {
            for (int i = instance.Properties.Count - 1; i >= 0; i--)
            {
                PropertyOverrideRecord over = instance.Properties[i];
                if (over.Field != LegacyCollisionMigration.LegacyField
                    || !context.Components.TryGetValue(over.Target, out ComponentInstance? staticMesh)
                    || staticMesh.Type.Name != LegacyCollisionMigration.StaticMeshTypeName
                    || !context.Entities.TryGetValue(over.Target.Owner(), out Entity? owner))
                {
                    continue;
                }
                bool enabled = PropertyValueJson.Import(over.ValueJson, ZnTypeRef.Bool, Registry) is ScalarValue scalar
                    && scalar.AsBool();
                ComponentInstance? collider = owner.Components.FirstOrDefault(
                    c => c.Type.Name == LegacyCollisionMigration.MeshColliderTypeName);
                if (!enabled)
                {
                    if (collider?.DerivedFrom is PrefabLink link)
                    {
                        string modeJson = PropertyValueJson.Export(new EnumValue(LegacyCollisionMigration.ModeNone));
                        if (FieldPath.TryApply(Registry, collider.Type, collider.Values, LegacyCollisionMigration.ModeField, modeJson))
                        {
                            over.ComponentLocalId = link.Target.ComponentLocalId;
                            over.Field = LegacyCollisionMigration.ModeField;
                            over.ValueJson = modeJson;
                            continue; // 読み替え済み(record は現行形になった)
                        }
                    }
                    instance.Properties.RemoveAt(i); // テンプレートも当たらない = 上書きは意味を持たない
                    continue;
                }
                if (collider == null && _entities.CreateComponent(LegacyCollisionMigration.MeshColliderTypeName) is { } added)
                {
                    added.Id = context.AllocateComponentId();
                    owner.AddComponent(added);
                    instance.AddedComponents.Add(new AddedComponentRecord
                    {
                        Path = over.Path,
                        Component = new ComponentRecord
                        {
                            Id = added.Id.Value,
                            TypeName = added.Type.Name,
                            Fields = StructValueTaggedCodec.Encode(added.Type, added.Values, Registry),
                        },
                    });
                }
                instance.Properties.RemoveAt(i);
            }
        }

        private void ApplyOverrides(PrefabInstanceRecord instance, Context context, List<Entity> localRoots)
        {
            MigrateLegacyCollisionOverrides(instance, context);

            // 値の上書き(葉の粒度)。落ちる上書き(宛先消滅・型変更等)は耐性挙動として無視するが、
            // 無警告は静かなデータ損失なので観測点(SerializationDiagnostics)へ流す。
            foreach (PropertyOverrideRecord over in instance.Properties)
            {
                if (!context.Components.TryGetValue(over.Target, out ComponentInstance? component))
                {
                    // テンプレートから消えた宛先 —— 上書きは落とす(Unity と同じ)
                    SerializationDiagnostics.WarnOnce(
                        $"prefab-override-target:{instance.Prefab}:{over.Path}#{over.ComponentLocalId}",
                        $"Prefab {instance.Prefab} の上書き {over.Path}#{over.ComponentLocalId}.{over.Field}: " +
                        "宛先コンポーネントがテンプレートに無いため適用できませんでした(保存で上書きは失われます)");
                    continue;
                }
                if (!FieldPath.TryApply(Registry, component.Type, component.Values, over.Field, over.ValueJson))
                {
                    SerializationDiagnostics.WarnOnce(
                        $"prefab-override-apply:{instance.Prefab}:{component.Type.Name}.{over.Field}",
                        $"Prefab {instance.Prefab} の上書き {component.Type.Name}.{over.Field}: 現行スキーマへ適用できず" +
                        "破棄しました(フィールドのリネームは ZNPROPERTY(Alias = 旧名)、型変更は上書きの再設定が必要です)");
                }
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
