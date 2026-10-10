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

        /// <summary>
        /// 編集中(未保存)のテンプレートを載せる / 外す(null)。載っている間 <see cref="Load"/> はこちらを返す
        /// = Prefab エディタでの確定が、保存を待たずに配置済みインスタンスへ届く。
        /// 既定は no-op(ライブ反映を持たない実装向け)。
        /// </summary>
        void SetLive(AssetId id, PrefabAsset? prefab)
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

            // この instance の上書きは**それを保存しているドキュメント(レベル)**のスコープで書かれている = 前置なし。
            // 追加(AddedEntities / AddedComponents)は実体化先のドキュメント自身が定義した個体 = 派生にしない(storingPrefix なし)。
            result.Roots.AddRange(Expand(
                instance, prefix: default, context, new List<AssetId>(), Array.Empty<ulong>(), storingPrefix: null));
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

            /// <summary>コンポーネントの所有 Entity(コンポーネントのキーは所有 Entity を含まないので、別の関連として持つ)。</summary>
            public Dictionary<TargetRef, Entity> ComponentOwners { get; } = new();

            /// <summary>この派生に付けるマーカ(所属インスタンスは常に**最外の**インスタンス)。</summary>
            public ulong OwnerInstanceId { get; init; }
        }

        /// <summary>
        /// 1 インスタンス(= 1 Prefab 資産)を展開し、そのルート群を返す。ネストは再帰。
        /// <paramref name="prefix"/> はこの prefab の中身に付くパスの接頭辞(ネストの深さぶん伸びる)。
        /// </summary>
        /// <param name="storedInScope">
        /// この instance の記録(上書き・追加)を**保存しているドキュメント**のスコープ(インスタンス id の連鎖)。
        /// 上書き / 追加された値の中のオブジェクト参照はこのスコープで書かれているので、これを前置して実体化先の
        /// スコープへ持ち上げる(テンプレート由来の値は <see cref="Hydrate"/> が自分のスコープを前置する)。
        /// </param>
        /// <param name="storingPrefix">
        /// この instance の記録を保存しているドキュメントの接頭辞。記録が足した個体(追加 Entity / コンポーネント)を**定義したのは
        /// そのドキュメント**なので、派生個体としてこのスコープで実体化する。null = 実体化先のドキュメント自身の記録
        /// (= そのドキュメントのローカルな個体。派生にせず、保存されている id のまま置く)。
        /// </param>
        private List<Entity> Expand(
            PrefabInstanceRecord instance, TargetRef prefix, Context context, List<AssetId> stack,
            IReadOnlyList<ulong> storedInScope, TargetRef? storingPrefix)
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
            ApplyOverrides(instance, prefix, context, localRoots, storedInScope, storingPrefix);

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
            // 2 段: 先に全部の配置を展開して宛先(context.Entities)へ登録し、それから親へ差し込む。展開しながら差し込むと、
            // 親が**後から展開される別の配置の中**にあるとき(A を B の中のエンティティの下へ動かした等)、その時点では親が未登録で
            // ルートへ落ち、cook の結果だけ親子関係が変わる(エディタの再読込は親が揃うのを待つので正しく繋がる)。
            var expanded = new List<(PrefabInstanceRecord Record, List<Entity> Roots)>();
            foreach (PrefabInstanceRecord nested in instances)
            {
                // ネストの記録はこの asset(prefix のドキュメント)に保存されている = その上書きのスコープは prefix のスコープ。
                expanded.Add((nested, Expand(
                    nested, prefix.Descend(nested.InstanceId), context, stack, ScopeOf(prefix, context), storingPrefix: prefix)));
            }
            foreach ((PrefabInstanceRecord nested, List<Entity> nestedRoots) in expanded)
            {
                // ネストの親は **この asset の中の話**(asset-local id)なので、prefix を付けて解決する。
                TargetRef? parentTarget = nested.Parent.Kind switch
                {
                    AnchorKind.Persisted => prefix.Descend(nested.Parent.PersistedEntityId),
                    AnchorKind.Target => nested.Parent.Target.Under(prefix),
                    _ => null,
                };
                foreach (Entity nestedRoot in nestedRoots)
                {
                    if (parentTarget is { } target && context.Entities.TryGetValue(target, out Entity? owner)
                        && Contains(nestedRoot, owner))
                    {
                        // 親の指定が循環している(A を B の中へ、B を A の中へ)。差し込むとどちらもルートから外れて消えるので、
                        // ルートに残して合成エラーにする(cook は失敗する)。
                        context.Result.Errors.Add(
                            $"Prefab インスタンスの親が循環しています(インスタンス {nested.InstanceId})。ルートに置きます。");
                        localRoots.Add(nestedRoot);
                    }
                    else if (parentTarget is { } resolved && context.Entities.TryGetValue(resolved, out owner))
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

        /// <summary><paramref name="entity"/> が <paramref name="root"/> 自身かその子孫か。</summary>
        private static bool Contains(Entity root, Entity entity) =>
            ReferenceEquals(root, entity) || root.Children.Any(child => Contains(child, entity));

        /// <summary>
        /// <paramref name="prefix"/> のドキュメントのスコープ = 実体化先から見たインスタンス id の連鎖。
        /// エディタのセッション(<see cref="Materialize"/>)は最外インスタンスを prefix に含めない(OwnerInstanceId が持つ)ので
        /// 先頭に足す。cook(<see cref="MaterializeLevel"/>)は prefix に全段が入っている(OwnerInstanceId = 0)。
        /// </summary>
        private static ulong[] ScopeOf(TargetRef prefix, Context context)
        {
            var scope = new List<ulong>();
            if (context.OwnerInstanceId != 0)
            {
                scope.Add(context.OwnerInstanceId);
            }
            if (!string.IsNullOrEmpty(prefix.Path))
            {
                foreach (string segment in prefix.Path.Split('/'))
                {
                    if (ulong.TryParse(segment, out ulong id))
                    {
                        scope.Add(id);
                    }
                }
            }
            return scope.ToArray();
        }

        /// <summary>値の中のオブジェクト参照へスコープを前置する(スコープが空なら何もしない)。</summary>
        private void LiftRefs(ComponentInstance component, IReadOnlyList<ulong> scope)
        {
            if (scope.Count != 0)
            {
                SceneObjectRefs.Rewrite(component.Type, component.Values, Registry, reference => reference.Prepend(scope));
            }
        }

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
                Visible = record.Visible,
                FolderPath = EntityFolderPath.Normalize(record.FolderPath),
            };
            entity.ChildFolders.AddRange(record.ChildFolders.Select(EntityFolderPath.Normalize).Where(path => path.Length > 0));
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
                // コンポーネントのキー = **定義した prefab のスコープ(prefix)+ id**。所有 Entity のパスにはぶら下げない。
                TargetRef componentTarget = prefix.DefinedComponent(componentRecord.Id);
                component.Id = context.PreviousComponents != null
                    && context.PreviousComponents.TryGetValue(componentTarget, out ComponentId previousComponent)
                        ? previousComponent
                        : context.AllocateComponentId();
                component.DerivedFrom = new PrefabLink(context.OwnerInstanceId, componentTarget);
                DecodeOrReport(componentRecord.Fields, component, tolerate, context,
                    $"Prefab のエンティティ {record.Name} のコンポーネント {componentRecord.TypeName}(id {componentRecord.Id})");
                // テンプレートの中の参照はテンプレートのスコープで書かれている → このテンプレートのスコープを前置する
                // (各インスタンスが自分の中を指す。レベル自身のレコード = スコープ空 = 何もしない)。
                LiftRefs(component, ScopeOf(prefix, context));
                entity.AddComponent(component);
                Register(context, componentTarget, component, entity);
            }
            if (legacyCollision && LegacyCollisionMigration.SynthesizeMeshCollider(entity, _entities) is { } synthesized)
            {
                // テンプレートが未保存(旧フィールドのまま)の間の派生 id。テンプレート側の再保存後は本物の
                // record id になり、この派生 id は使われなくなる(上書きの宛先はマージ時にエンティティ内の
                // MeshCollider を型で探して付け直すので、id の違いは問題にならない。ApplyOverrides 参照)。
                TargetRef syntheticTarget = prefix.DefinedComponent(legacyStaticMeshId | kMigratedComponentBit);
                synthesized.Id = context.PreviousComponents != null
                    && context.PreviousComponents.TryGetValue(syntheticTarget, out ComponentId previousSynthetic)
                        ? previousSynthetic
                        : context.AllocateComponentId();
                synthesized.DerivedFrom = new PrefabLink(context.OwnerInstanceId, syntheticTarget);
                Register(context, syntheticTarget, synthesized, entity);
            }

            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(Hydrate(child, prefix, context));
            }
            return entity;
        }

        private static void Register(Context context, TargetRef target, ComponentInstance component, Entity owner)
        {
            if (context.Components.ContainsKey(target))
            {
                // 同じ定義元・同じ id が 2 個 = 壊れたデータ。後勝ちで黙って差し替えず、報告して最初の 1 個を残す。
                context.Result.Errors.Add($"コンポーネントのキーが重複しています({target})。2 個目は宛先として登録しません。");
                return;
            }
            context.Components[target] = component;
            context.ComponentOwners[target] = owner;
            context.Result.ComponentIds[target] = component.Id;
        }

        /// <summary>
        /// 旧 <c>StaticMeshComponent._collisionEnabled</c> への上書きを現行形へ読み替える(Collision.md §3-6)。
        /// false 上書き → 同エンティティの MeshCollider に <c>_mode = None</c> の上書き(record も書き換え=再保存で確定)。
        /// true 上書き(テンプレートが false だった)→ MeshCollider をインスタンス側で追加(AddedComponents)。
        /// 宛先が無い/不定の場合は record を落とす(旧挙動との差は出ないので警告のみ)。
        /// </summary>
        private void MigrateLegacyCollisionOverrides(PrefabInstanceRecord instance, TargetRef prefix, Context context)
        {
            for (int i = instance.Properties.Count - 1; i >= 0; i--)
            {
                PropertyOverrideRecord over = instance.Properties[i];
                if (over.Field != LegacyCollisionMigration.LegacyField
                    || !context.Components.TryGetValue(over.Target.Under(prefix), out ComponentInstance? staticMesh)
                    || staticMesh.Type.Name != LegacyCollisionMigration.StaticMeshTypeName
                    || !context.ComponentOwners.TryGetValue(over.Target.Under(prefix), out Entity? owner))
                {
                    continue;
                }
                bool enabled = PropertyValueJson.Import(over.ValueJson, ZnTypeRef.Bool, Registry) is ScalarValue scalar
                    && scalar.AsBool();
                ComponentInstance? collider = owner.Components.FirstOrDefault(
                    c => c.Type.Name == LegacyCollisionMigration.MeshColliderTypeName);
                if (!enabled)
                {
                    if (collider?.DerivedFrom is PrefabLink link && link.Target.RelativeTo(prefix) is { } colliderTarget)
                    {
                        string modeJson = PropertyValueJson.Export(new EnumValue(LegacyCollisionMigration.ModeNone));
                        if (FieldPath.TryApply(Registry, collider.Type, collider.Values, LegacyCollisionMigration.ModeField, modeJson))
                        {
                            over.Path = colliderTarget.Path;
                            over.ComponentLocalId = colliderTarget.ComponentLocalId;
                            over.Field = LegacyCollisionMigration.ModeField;
                            over.ValueJson = modeJson;
                            continue; // 読み替え済み(record は現行形になった)
                        }
                    }
                    instance.Properties.RemoveAt(i); // テンプレートも当たらない = 上書きは意味を持たない
                    continue;
                }
                if (collider == null && (owner.DerivedFrom as PrefabLink)?.Target.RelativeTo(prefix) is { } ownerTarget
                    && _entities.CreateComponent(LegacyCollisionMigration.MeshColliderTypeName) is { } added)
                {
                    added.Id = context.AllocateComponentId();
                    owner.AddComponent(added);
                    instance.AddedComponents.Add(new AddedComponentRecord
                    {
                        Path = ownerTarget.Path,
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

        private void ApplyOverrides(
            PrefabInstanceRecord instance, TargetRef prefix, Context context, List<Entity> localRoots,
            IReadOnlyList<ulong> storedInScope, TargetRef? storingPrefix)
        {
            // **宛先のスコープと値のスコープは別**:
            //  - 宛先(上書き・削除・追加先のパス)は「このインスタンスの中身からの相対」→ 中身の接頭辞(prefix)を継ぎ足して解決する。
            //  - 値の中のオブジェクト参照は「この記録を保存しているドキュメントのスコープ」で書かれている → storedInScope を前置して
            //    実体化先のスコープへ持ち上げる(レベル直下のインスタンス = スコープ空 = 変換なし)。
            Func<ZnTypeRef, PropertyValue, PropertyValue>? liftRefs = storedInScope.Count == 0
                ? null
                : (type, value) => SceneObjectRefs.Map(type, value, Registry, reference => reference.Prepend(storedInScope));
            MigrateLegacyCollisionOverrides(instance, prefix, context);

            // 値の上書き(葉の粒度)。落ちる上書き(宛先消滅・型変更等)は耐性挙動として無視するが、
            // 無警告は静かなデータ損失なので観測点(SerializationDiagnostics)へ流す。
            foreach (PropertyOverrideRecord over in instance.Properties)
            {
                if (!context.Components.TryGetValue(over.Target.Under(prefix), out ComponentInstance? component))
                {
                    // テンプレートから消えた宛先 —— 今回は当てられない。記録そのものは保存で持ち越す(相手が戻れば再び効く)。
                    SerializationDiagnostics.WarnOnce(
                        $"prefab-override-target:{instance.Prefab}:{over.Target}",
                        $"Prefab {instance.Prefab} の上書き {over.Target}.{over.Field}: " +
                        "宛先コンポーネントがテンプレートに無いため適用できませんでした(記録は保持されます)");
                    continue;
                }
                if (!FieldPath.TryApply(Registry, component.Type, component.Values, over.Field, over.ValueJson, liftRefs))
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
                TargetRef target = removed.ToTarget().Under(prefix);
                if (context.Components.TryGetValue(target, out ComponentInstance? component)
                    && context.ComponentOwners.TryGetValue(target, out Entity? owner))
                {
                    owner.RemoveComponent(component);
                    context.Components.Remove(target);
                    context.ComponentOwners.Remove(target);
                    context.Result.ComponentIds.Remove(target);
                }
            }
            foreach (TargetPathRecord removed in instance.RemovedEntities)
            {
                if (!context.Entities.TryGetValue(removed.ToTarget().Under(prefix), out Entity? entity))
                {
                    continue;
                }
                Detach(entity, context, localRoots);
            }

            // 構造: 追加。足した個体を**定義したのは、この記録を保存しているドキュメント**:
            //  - storingPrefix == null(実体化先のドキュメント自身の記録)= ローカルな個体。派生にせず、保存されている id のまま置く
            //    (ブロブが正本。保存のときにまた記録へ拾われる)。
            //  - それ以外(Prefab 資産の中のネストの記録)= 派生個体。キーは storingPrefix のスコープ + id。所有 Entity が内側の
            //    prefab のものでも、コンポーネントのスコープは足した側 = テンプレート由来の同じ番号と衝突しない。
            foreach (AddedComponentRecord added in instance.AddedComponents)
            {
                if (!context.Entities.TryGetValue(new TargetRef(added.Path).Under(prefix), out Entity? owner))
                {
                    // 追加先がテンプレートから消えている —— 今回は置けない。記録は保存で持ち越す(相手が戻れば再び付く)。
                    SerializationDiagnostics.WarnOnce(
                        $"prefab-added-component-owner:{instance.Prefab}:{added.Path}#{added.Component.Id}",
                        $"Prefab {instance.Prefab} の追加コンポーネント {added.Component.TypeName}: 追加先 {added.Path} が" +
                        "テンプレートに無いため実体化できませんでした(記録は保持されます)");
                    continue;
                }
                if (_entities.CreateComponent(added.Component.TypeName) is not { } component)
                {
                    continue;
                }
                TargetRef? derivedTarget = storingPrefix?.DefinedComponent(added.Component.Id);
                if (derivedTarget is { } key)
                {
                    component.Id = context.PreviousComponents != null
                        && context.PreviousComponents.TryGetValue(key, out ComponentId previousComponent)
                            ? previousComponent
                            : context.AllocateComponentId();
                    component.DerivedFrom = new PrefabLink(context.OwnerInstanceId, key);
                }
                else
                {
                    component.Id = new ComponentId(added.Component.Id);
                }
                DecodeOrReport(added.Component.Fields, component, tolerate: null, context,
                    $"Prefab {instance.Prefab} のインスタンスで追加したコンポーネント {added.Component.TypeName}(id {added.Component.Id})");
                LiftRefs(component, storedInScope);
                owner.AddComponent(component);
                if (derivedTarget is { } registered)
                {
                    Register(context, registered, component, owner);
                }
            }
            foreach (AddedEntityRecord added in instance.AddedEntities)
            {
                Entity? parent = null;
                if (!string.IsNullOrEmpty(added.ParentPath)
                    && !context.Entities.TryGetValue(new TargetRef(added.ParentPath).Under(prefix), out parent))
                {
                    // 親がテンプレートから消えている。ルートへ逃がすと、保存で「ルート直下に足した」記録へ化けて元の位置を失う。
                    // 今回は置かず、記録は保存で持ち越す(親が戻れば元の位置へ戻る)。
                    SerializationDiagnostics.WarnOnce(
                        $"prefab-added-entity-parent:{instance.Prefab}:{added.ParentPath}/{added.Entity.Id}",
                        $"Prefab {instance.Prefab} の追加エンティティ {added.Entity.Name}: 親 {added.ParentPath} が" +
                        "テンプレートに無いため実体化できませんでした(記録は保持されます)");
                    continue;
                }
                // 派生(ネストの記録)= 定義元のスコープで通常の派生個体として実体化する(id の引き継ぎ・参照の持ち上げも同じ経路)。
                Entity entity = storingPrefix is { } definedIn
                    ? Hydrate(added.Entity, definedIn, context)
                    : HydrateAdded(added.Entity, storedInScope, context);
                if (parent != null)
                {
                    parent.Children.Insert(Math.Clamp(added.Index, 0, parent.Children.Count), entity);
                }
                else
                {
                    localRoots.Insert(Math.Clamp(added.Index, 0, localRoots.Count), entity);
                }
            }
        }

        /// <summary>
        /// 保存された値を読む。壊れていたら(不正なヘッダ・途中切れ等)**合成エラー**にする: 値は読めたところまで(残りは既定値)で
        /// エディタは開けるが、cook は失敗する(不完全な値を黙ってゲームへ出さない)。エディタにも警告を 1 回出す。
        /// </summary>
        private void DecodeOrReport(
            byte[] fields, ComponentInstance component, IReadOnlySet<string>? tolerate, Context context, string where)
        {
            try
            {
                StructValueTaggedCodec.Decode(fields, component.Type, component.Values, Registry, tolerate);
            }
            catch (Exception exception)
            {
                string message = $"{where} の保存された値が壊れています({exception.Message})。読めた所まで(残りは既定値)で開きます。";
                context.Result.Errors.Add(message);
                SerializationDiagnostics.WarnOnce($"prefab-decode:{where}", message);
            }
        }

        // 実体化先のドキュメント自身が足したエンティティは派生ではない(DerivedFrom を立てない)。id はブロブに焼かれた値をそのまま使う。
        private Entity HydrateAdded(EntityRecord record, IReadOnlyList<ulong> storedInScope, Context context)
        {
            var entity = new Entity(record.Name)
            {
                Id = new EntityId(record.Id),
                Visible = record.Visible,
                FolderPath = EntityFolderPath.Normalize(record.FolderPath),
            };
            entity.ChildFolders.AddRange(record.ChildFolders.Select(EntityFolderPath.Normalize).Where(path => path.Length > 0));
            foreach (ComponentRecord componentRecord in record.Components)
            {
                if (_entities.CreateComponent(componentRecord.TypeName) is not { } component)
                {
                    continue;
                }
                component.Id = new ComponentId(componentRecord.Id);
                DecodeOrReport(componentRecord.Fields, component, tolerate: null, context,
                    $"インスタンスで追加したエンティティ {record.Name} のコンポーネント {componentRecord.TypeName}(id {componentRecord.Id})");
                LiftRefs(component, storedInScope);
                entity.AddComponent(component);
            }
            foreach (EntityRecord child in record.Children)
            {
                entity.Children.Add(HydrateAdded(child, storedInScope, context));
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
