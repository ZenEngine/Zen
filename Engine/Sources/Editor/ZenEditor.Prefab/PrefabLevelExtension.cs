using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// ドキュメント(レベル / Prefab)に Prefab インスタンスを載せる拡張。
    ///
    /// <list type="bullet">
    /// <item><b>Hydrate</b>(読込): ブロブ(参照 + 疎な差分)→ 派生エンティティを実体化してツリーへ挿す</item>
    /// <item><b>Capture</b>(保存直前): 派生ツリーの現状を**テンプレートと diff** して、ブロブを作り直す。
    /// この後の永続化は派生を除外するので、ここで退避しそこねた編集は消える</item>
    /// </list>
    ///
    /// <para>
    /// 上書きは**編集時に記録しない**(詳細パネルは document を通らないため、変更ストリームからは導出できない)。
    /// 保存時に diff で導出する ── 値をテンプレートと同じに戻せば上書きが自然に消える(= Revert が特別扱い不要)。
    /// </para>
    /// </summary>
    public sealed class PrefabLevelExtension : IEntityDocumentExtension
    {
        public const string ExtensionKind = "prefab";

        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;

        // 開いているドキュメントごとの状態(1 エディタで複数ドキュメントが開くため document をキーにする)。
        private readonly Dictionary<EntityDocument, DocumentState> _states = new();

        public PrefabLevelExtension(IPrefabSource source, EntityFactory entities)
        {
            _source = source;
            _entities = entities;
        }

        public string Kind => ExtensionKind;

        private sealed class DocumentState
        {
            public List<PrefabInstanceRecord> Instances { get; } = new();

            /// <summary>再マージで id を引き継ぐための対応表(instance id → TargetRef → id)。</summary>
            public Dictionary<ulong, Dictionary<TargetRef, EntityId>> EntityIds { get; } = new();

            public Dictionary<ulong, Dictionary<TargetRef, ComponentId>> ComponentIds { get; } = new();

            /// <summary>テンプレートを上書きなしで実体化したもの(diff の基準・詳細パネルの "元の値")。</summary>
            public Dictionary<ulong, BaselineSnapshot> Baselines { get; } = new();

            /// <summary>各インスタンスが読んだ Prefab(ネスト含む)。どの保存がどのインスタンスに効くか。</summary>
            public Dictionary<ulong, HashSet<AssetId>> Dependencies { get; } = new();
        }

        /// <summary>上書きを当てていないテンプレートのスナップショット(TargetRef で引ける)。</summary>
        public sealed class BaselineSnapshot
        {
            public Dictionary<TargetRef, Entity> Entities { get; } = new();

            public Dictionary<TargetRef, ComponentInstance> Components { get; } = new();
        }

        private DocumentState State(EntityDocument document)
        {
            if (!_states.TryGetValue(document, out DocumentState? state))
            {
                state = new DocumentState();
                _states[document] = state;
            }
            return state;
        }

        /// <summary>このドキュメントに配置されている Prefab インスタンス(読み取り専用)。</summary>
        public IReadOnlyList<PrefabInstanceRecord> Instances(EntityDocument document) => State(document).Instances;

        /// <summary>
        /// インスタンス id → 参照している Prefab の <see cref="AssetId"/>(未登録なら null)。
        /// アウトライナー等が「インスタンス行から元 Prefab を開く」ときの解決に使う。
        /// </summary>
        public AssetId? PrefabFor(EntityDocument document, ulong instanceId) =>
            State(document).Instances.FirstOrDefault(i => i.InstanceId == instanceId)?.Prefab;

        /// <summary>直近のマージで確定した TargetRef → EntityId(再マージで id を引き継ぐために使う)。</summary>
        public IReadOnlyDictionary<TargetRef, EntityId>? EntityIdsFor(EntityDocument document, ulong instanceId) =>
            State(document).EntityIds.TryGetValue(instanceId, out Dictionary<TargetRef, EntityId>? ids) ? ids : null;

        /// <summary>直近のマージで確定した TargetRef → ComponentId。</summary>
        public IReadOnlyDictionary<TargetRef, ComponentId>? ComponentIdsFor(EntityDocument document, ulong instanceId) =>
            State(document).ComponentIds.TryGetValue(instanceId, out Dictionary<TargetRef, ComponentId>? ids) ? ids : null;

        // ===== 直列化(ブロブ) =====

        /// <summary>アセットの拡張ブロブを読む(ネストの解決で <see cref="PrefabMerger"/> も使う)。</summary>
        public static PrefabExtensionData Read(EntityAsset asset)
        {
            DocumentExtensionRecord? blob = asset.Extensions
                .FirstOrDefault(e => string.Equals(e.Kind, ExtensionKind, StringComparison.Ordinal));
            return Decode(blob?.Data);
        }

        private static PrefabExtensionData Decode(byte[]? data)
        {
            if (data is not { Length: > 0 })
            {
                return new PrefabExtensionData();
            }
            try
            {
                return (PrefabExtensionData)new FieldTaggedSerializer()
                    .DeserializeRuntime(data, typeof(PrefabExtensionData));
            }
            catch
            {
                return new PrefabExtensionData(); // 壊れたブロブは無視(ドキュメントは開ける)
            }
        }

        // ===== 読込 =====

        public void Hydrate(EntityDocument document, byte[]? data)
        {
            DocumentState state = State(document);
            state.Instances.Clear();
            state.EntityIds.Clear();
            state.ComponentIds.Clear();
            state.Baselines.Clear();
            state.Instances.AddRange(Decode(data).Instances);

            foreach (PrefabInstanceRecord instance in state.Instances)
            {
                PrefabMergeResult result = Merge(document, instance, state);
                foreach (Entity root in result.Roots)
                {
                    Insert(document, root, instance.Parent, instance.Index);
                }
            }
        }

        private PrefabMergeResult Merge(EntityDocument document, PrefabInstanceRecord instance, DocumentState state)
        {
            state.EntityIds.TryGetValue(instance.InstanceId, out Dictionary<TargetRef, EntityId>? previousEntities);
            state.ComponentIds.TryGetValue(instance.InstanceId, out Dictionary<TargetRef, ComponentId>? previousComponents);

            PrefabMergeResult result = new PrefabMerger(_source, _entities).Materialize(
                instance, document.AllocateEntityId, document.AllocateComponentId,
                previousEntities, previousComponents);

            state.EntityIds[instance.InstanceId] = result.EntityIds;
            state.ComponentIds[instance.InstanceId] = result.ComponentIds;
            state.Dependencies[instance.InstanceId] = result.Dependencies;

            // ベースライン(上書き無しのテンプレート)は**マージした瞬間に固定する**。
            // 遅延計算にすると、テンプレートが差し替わった後に基準が作られ、テンプレート側の変更が
            // 「インスタンスの上書き」として diff に焼き付いてしまう(= 更新が届かない)。
            state.Baselines[instance.InstanceId] = BuildBaseline(instance);
            return result;
        }

        private BaselineSnapshot BuildBaseline(PrefabInstanceRecord instance)
        {
            ulong nextId = 0;
            PrefabMergeResult baseline = new PrefabMerger(_source, _entities).Materialize(
                new PrefabInstanceRecord
                {
                    InstanceId = instance.InstanceId,
                    PrefabLow = instance.PrefabLow,
                    PrefabHigh = instance.PrefabHigh,
                },
                () => new EntityId(++nextId),   // id は使い捨て(値と構造しか見ない)
                () => new ComponentId(++nextId));

            var snapshot = new BaselineSnapshot();
            foreach (Entity root in baseline.Roots)
            {
                CollectDerived(root, snapshot.Entities, snapshot.Components);
            }
            return snapshot;
        }

        // Hydrate 時点では索引が未構築(EntityDocument は seed → 拡張 → 索引の順)なので、木を直接辿る。
        private static void Insert(EntityDocument document, Entity entity, AnchorRef anchor, int index)
        {
            IList<Entity> siblings = document.Asset.Entities;
            if (anchor.Kind == AnchorKind.Persisted
                && FindById(document.Asset.Entities, new EntityId(anchor.PersistedEntityId)) is { } parent)
            {
                siblings = parent.Children;
            }
            siblings.Insert(Math.Clamp(index, 0, siblings.Count), entity);
        }

        private static Entity? FindById(IEnumerable<Entity> entities, EntityId id)
        {
            foreach (Entity entity in entities)
            {
                if (entity.Id == id)
                {
                    return entity;
                }
                if (FindById(entity.Children, id) is { } found)
                {
                    return found;
                }
            }
            return null;
        }

        // ===== 保存(diff で上書きを導出) =====

        public byte[]? Capture(EntityDocument document)
        {
            DocumentState state = State(document);
            if (state.Instances.Count == 0)
            {
                return null;
            }

            var data = new PrefabExtensionData();
            foreach (PrefabInstanceRecord instance in state.Instances)
            {
                data.Instances.Add(CaptureInstance(document, instance));
            }
            return new FieldTaggedSerializer().SerializeRuntime(data);
        }

        /// <summary>
        /// テンプレートを**上書きなし**で実体化したスナップショット(diff の基準・詳細パネルの "元の値")。
        /// ドキュメントごとにキャッシュし、テンプレートが保存されたら <see cref="InvalidateBaselines"/> で捨てる。
        /// </summary>
        public BaselineSnapshot Baseline(EntityDocument document, ulong instanceId)
        {
            DocumentState state = State(document);
            if (state.Baselines.TryGetValue(instanceId, out BaselineSnapshot? pinned))
            {
                return pinned;
            }
            // 通常は Merge が固定済み。取りこぼしは作って返す(空を返して静かに上書きを失わない)。
            BaselineSnapshot snapshot = state.Instances.FirstOrDefault(i => i.InstanceId == instanceId) is { } instance
                ? BuildBaseline(instance)
                : new BaselineSnapshot();
            state.Baselines[instanceId] = snapshot;
            return snapshot;
        }

        /// <summary>詳細パネルの「元の値」= テンプレートのフィールド値(上書きされていなければ現在値と一致する)。</summary>
        public PropertyValue? TemplateValue(EntityDocument document, PrefabLink link, string fieldName) =>
            Baseline(document, link.InstanceId).Components.TryGetValue(link.Target, out ComponentInstance? component)
                ? component.Values.Field(fieldName)
                : null;

        private PrefabInstanceRecord CaptureInstance(EntityDocument document, PrefabInstanceRecord instance)
        {
            BaselineSnapshot snapshot = Baseline(document, instance.InstanceId);
            Dictionary<TargetRef, Entity> baselineEntities = snapshot.Entities;
            Dictionary<TargetRef, ComponentInstance> baselineComponents = snapshot.Components;

            // 現状 = ドキュメント上の派生ツリー(このインスタンスのもの)。
            var liveEntities = new Dictionary<TargetRef, Entity>();
            var liveComponents = new Dictionary<TargetRef, ComponentInstance>();
            var liveRoots = new List<Entity>();
            CollectLive(document, instance.InstanceId, liveEntities, liveComponents, liveRoots);

            var captured = new PrefabInstanceRecord
            {
                InstanceId = instance.InstanceId,
                PrefabLow = instance.PrefabLow,
                PrefabHigh = instance.PrefabHigh,
                Index = instance.Index,
                ParentEntityId = instance.ParentEntityId,
                ParentTargetPath = instance.ParentTargetPath,
            };

            // 配置(親/位置)は現状から取り直す(Outliner で動かされていても追従する)。
            if (liveRoots.Count > 0)
            {
                (AnchorRef anchor, int index) = Locate(document, liveRoots[0]);
                captured.ParentEntityId = anchor.Kind == AnchorKind.Persisted ? anchor.PersistedEntityId : 0;
                captured.ParentTargetPath = anchor.Kind == AnchorKind.Target ? anchor.Target.Path : string.Empty;
                captured.Index = index;
            }

            // ① 値の上書き(葉の粒度・schema-aware)。
            foreach ((TargetRef target, ComponentInstance live) in liveComponents)
            {
                if (!baselineComponents.TryGetValue(target, out ComponentInstance? template))
                {
                    continue; // テンプレートに無い = 追加コンポーネント(② で拾う)
                }
                foreach (FieldPath.Override over in FieldPath.Diff(
                    _entities.Registry, live.Type, template.Values, live.Values))
                {
                    captured.Properties.Add(new PropertyOverrideRecord
                    {
                        Path = target.Path,
                        ComponentLocalId = target.ComponentLocalId,
                        Field = over.Path,
                        ValueJson = PropertyValueJson.Export(over.Value),
                    });
                }
            }

            // ② 構造: 削除(テンプレートに在って現状に無い)。
            foreach (TargetRef target in baselineEntities.Keys.Where(t => !liveEntities.ContainsKey(t)))
            {
                captured.RemovedEntities.Add(TargetPathRecord.From(target));
            }
            foreach (TargetRef target in baselineComponents.Keys.Where(t => !liveComponents.ContainsKey(t)))
            {
                // 所有エンティティごと消えている場合は RemovedEntities が担うので二重に書かない。
                if (liveEntities.ContainsKey(target.Owner()))
                {
                    captured.RemovedComponents.Add(TargetPathRecord.From(target));
                }
            }

            // ③ 構造: 追加(派生マーカを持たないもの = インスタンス側で足されたもの)。
            foreach ((TargetRef target, Entity live) in liveEntities)
            {
                foreach (ComponentInstance component in live.Components.Where(c => c.DerivedFrom == null))
                {
                    captured.AddedComponents.Add(new AddedComponentRecord
                    {
                        Path = target.Path,
                        Component = CaptureComponent(component),
                    });
                }
                for (int i = 0; i < live.Children.Count; i++)
                {
                    Entity child = live.Children[i];
                    if (child.DerivedFrom == null)
                    {
                        captured.AddedEntities.Add(new AddedEntityRecord
                        {
                            ParentPath = target.Path,
                            Index = i,
                            Entity = CaptureEntity(child),
                        });
                    }
                }
            }

            return captured;
        }

        private static void CollectDerived(
            Entity entity,
            Dictionary<TargetRef, Entity> entities,
            Dictionary<TargetRef, ComponentInstance> components)
        {
            if (entity.DerivedFrom is PrefabLink link)
            {
                entities[link.Target] = entity;
                foreach (ComponentInstance component in entity.Components)
                {
                    if (component.DerivedFrom is PrefabLink componentLink)
                    {
                        components[componentLink.Target] = component;
                    }
                }
            }
            foreach (Entity child in entity.Children)
            {
                CollectDerived(child, entities, components);
            }
        }

        private static void CollectLive(
            EntityDocument document,
            ulong instanceId,
            Dictionary<TargetRef, Entity> entities,
            Dictionary<TargetRef, ComponentInstance> components,
            List<Entity> roots)
        {
            void Walk(Entity entity, bool parentBelongs)
            {
                bool belongs = entity.DerivedFrom is PrefabLink link && link.InstanceId == instanceId;
                if (belongs)
                {
                    var entityLink = (PrefabLink)entity.DerivedFrom!;
                    entities[entityLink.Target] = entity;
                    if (!parentBelongs)
                    {
                        roots.Add(entity);
                    }
                    foreach (ComponentInstance component in entity.Components)
                    {
                        if (component.DerivedFrom is PrefabLink componentLink
                            && componentLink.InstanceId == instanceId)
                        {
                            components[componentLink.Target] = component;
                        }
                    }
                }
                foreach (Entity child in entity.Children)
                {
                    Walk(child, belongs);
                }
            }

            foreach (Entity root in document.Asset.Entities)
            {
                Walk(root, parentBelongs: false);
            }
        }

        /// <summary>ドキュメント上での <paramref name="entity"/> の親と位置(インスタンスの配置の再取得)。</summary>
        private static (AnchorRef Anchor, int Index) Locate(EntityDocument document, Entity entity)
        {
            EntityId parentId = document.Index.ParentOf(entity.Id);
            if (!parentId.IsValid)
            {
                return (AnchorRef.Root(), document.Asset.Entities.IndexOf(entity));
            }
            if (!document.Index.TryGetEntity(parentId, out Entity parent))
            {
                return (AnchorRef.Root(), 0);
            }
            int index = parent.Children.IndexOf(entity);
            return parent.DerivedFrom is PrefabLink link
                ? (AnchorRef.ForTarget(link.Target), index)
                : (AnchorRef.ForPersisted(parentId.Value), index);
        }

        private ComponentRecord CaptureComponent(ComponentInstance component) => new()
        {
            Id = component.Id.Value,
            TypeName = component.Type.Name,
            Fields = StructValueTaggedCodec.Encode(component.Type, component.Values, _entities.Registry),
        };

        private EntityRecord CaptureEntity(Entity entity)
        {
            var record = new EntityRecord { Id = entity.Id.Value, Name = entity.Name };
            foreach (ComponentInstance component in entity.Components)
            {
                record.Components.Add(CaptureComponent(component));
            }
            foreach (Entity child in entity.Children)
            {
                record.Children.Add(CaptureEntity(child));
            }
            return record;
        }

        // ===== 伝播(テンプレートが保存された) =====

        /// <summary>
        /// <paramref name="savedPrefab"/> が保存されたので、それを使っているインスタンスを更新する。
        /// **レベルを開き直さずに反映される**。
        ///
        /// <para>順序が肝:</para>
        /// <list type="number">
        /// <item><b>先に</b>現在の上書きを capture する(**古いテンプレートを基準**にした diff。テンプレートを
        /// 読み直した後に diff すると、テンプレート側の変更が「インスタンスの上書き」として焼き付いてしまう)</item>
        /// <item>テンプレートとベースラインを捨てて読み直す</item>
        /// <item>再マージ(**同じ TargetRef には同じ id** を引き継ぐ)</item>
        /// <item>現状との差分だけを <see cref="EntityDocument.ApplyDerivedChanges"/> で適用
        /// (Undo に積まない・dirty にしない・Outliner と SceneSync へは流れる)</item>
        /// </list>
        /// </summary>
        public void Propagate(EntityDocument document, AssetId savedPrefab)
        {
            DocumentState state = State(document);
            List<PrefabInstanceRecord> affected = state.Instances
                .Where(i => state.Dependencies.TryGetValue(i.InstanceId, out HashSet<AssetId>? deps)
                            && deps.Contains(savedPrefab))
                .ToList();
            if (affected.Count == 0)
            {
                return;
            }

            // ① 現在の上書きを取り込む(古いベースライン基準)。
            var refreshed = new List<PrefabInstanceRecord>();
            foreach (PrefabInstanceRecord instance in affected)
            {
                PrefabInstanceRecord captured = CaptureInstance(document, instance);
                int index = state.Instances.IndexOf(instance);
                state.Instances[index] = captured;
                refreshed.Add(captured);
            }

            // ② テンプレートを読み直す。
            _source.Invalidate(savedPrefab);
            state.Baselines.Clear();

            // ③④ 再マージ → 差分だけ適用。
            var changes = new List<ISceneChange>();
            foreach (PrefabInstanceRecord instance in refreshed)
            {
                PrefabMergeResult merged = Merge(document, instance, state);
                changes.AddRange(DiffAgainstLive(document, instance, merged));
            }
            document.ApplyDerivedChanges(changes);
        }

        /// <summary>再マージ結果と現状の差分を <see cref="ISceneChange"/> の列にする(順序: 削除 → 生成/移動/値)。</summary>
        private List<ISceneChange> DiffAgainstLive(
            EntityDocument document, PrefabInstanceRecord instance, PrefabMergeResult merged)
        {
            var changes = new List<ISceneChange>();

            var liveEntities = new Dictionary<TargetRef, Entity>();
            var liveComponents = new Dictionary<TargetRef, ComponentInstance>();
            var liveRoots = new List<Entity>();
            CollectLive(document, instance.InstanceId, liveEntities, liveComponents, liveRoots);

            var newEntities = new Dictionary<TargetRef, Entity>();
            var newComponents = new Dictionary<TargetRef, ComponentInstance>();
            foreach (Entity root in merged.Roots)
            {
                CollectDerived(root, newEntities, newComponents);
            }

            // ① 削除: テンプレートから消えたエンティティ(親も消えるなら親に任せる = DeleteEntity は部分木ごと消す)。
            foreach ((TargetRef target, Entity live) in liveEntities)
            {
                if (newEntities.ContainsKey(target) || ParentTarget(document, live) is { } parent
                    && liveEntities.ContainsKey(parent) && !newEntities.ContainsKey(parent))
                {
                    continue;
                }
                changes.Add(new DeleteEntity(live.Id));
            }

            // ② 生成 / 移動 / 改名 / 値: 新しいツリーを親から辿る。
            EntityId anchor = liveRoots.Count > 0 ? document.Index.ParentOf(liveRoots[0].Id) : EntityId.None;
            for (int i = 0; i < merged.Roots.Count; i++)
            {
                Walk(merged.Roots[i], anchor, i);
            }
            return changes;

            void Walk(Entity node, EntityId parentId, int index)
            {
                TargetRef target = ((PrefabLink)node.DerivedFrom!).Target;
                if (!liveEntities.TryGetValue(target, out Entity? live))
                {
                    // 新しく生えたノード。子を外して親→子の順で作る(SceneSync は 1 変更 = 1 entity)。
                    var newChildren = node.Children.ToList();
                    node.Children.Clear();
                    changes.Add(new CreateEntity(node, parentId, index));
                    for (int i = 0; i < newChildren.Count; i++)
                    {
                        Walk(newChildren[i], node.Id, i);
                    }
                    return;
                }

                if (document.Index.ParentOf(live.Id) != parentId)
                {
                    changes.Add(new ReparentEntity(live.Id, parentId, index));
                }
                if (!string.Equals(live.Name, node.Name, StringComparison.Ordinal))
                {
                    changes.Add(new RenameEntity(live.Id, node.Name));
                }

                foreach (ComponentInstance component in node.Components)
                {
                    if (component.DerivedFrom is not PrefabLink componentLink)
                    {
                        continue; // インスタンス側で足したもの(現状にも同じものが在る)
                    }
                    if (liveComponents.TryGetValue(componentLink.Target, out ComponentInstance? liveComponent))
                    {
                        // 値が変わったときだけ送る(無変化の再送でランタイムを揺らさない)。
                        if (!PropertyValueComparer.Equal(liveComponent.Values, component.Values))
                        {
                            changes.Add(new SetComponentValuesChange(live.Id, liveComponent, component.Values));
                        }
                    }
                    else
                    {
                        changes.Add(new AddComponentChange(live.Id, component));
                    }
                }
                foreach (ComponentInstance liveComponent in live.Components.ToList())
                {
                    if (liveComponent.DerivedFrom is PrefabLink link && !newComponents.ContainsKey(link.Target))
                    {
                        changes.Add(new RemoveComponentChange(live.Id, liveComponent));
                    }
                }

                for (int i = 0; i < node.Children.Count; i++)
                {
                    if (node.Children[i].DerivedFrom is PrefabLink)
                    {
                        Walk(node.Children[i], live.Id, i);
                    }
                }
            }
        }

        /// <summary>ドキュメント上での親の TargetRef(親が派生でなければ null)。</summary>
        private static TargetRef? ParentTarget(EntityDocument document, Entity entity)
        {
            EntityId parentId = document.Index.ParentOf(entity.Id);
            return parentId.IsValid
                   && document.Index.TryGetEntity(parentId, out Entity parent)
                   && parent.DerivedFrom is PrefabLink link
                ? link.Target
                : null;
        }

        // ===== 配置(エディタ操作) =====

        /// <summary>
        /// Prefab をドキュメントへ配置する。**1 操作 = 1 Undo エントリ**(インスタンスの登録 + 派生エンティティの生成)。
        /// 派生ツリーは entity 単位の <see cref="CreateEntity"/> として適用するので、SceneSync も Outliner も
        /// 既存経路のまま追従する(子まで正しく Spawn される)。
        /// 戻り値 = 生成したルートエンティティ(呼び出し側の「生成 → 選択」用)。失敗(読込不可/循環)は null。
        /// </summary>
        public Entity? Instantiate(EntityDocument document, AssetId prefab, EntityId parent, int index)
        {
            DocumentState state = State(document);
            var record = new PrefabInstanceRecord
            {
                InstanceId = NextInstanceId(state),
                PrefabLow = prefab.Low,
                PrefabHigh = prefab.High,
                ParentEntityId = parent.Value,
                Index = index,
            };

            PrefabMergeResult result = Merge(document, record, state);
            if (result.Roots.Count == 0)
            {
                return null; // 読み込めない / 循環 —— 何も置かない
            }

            var changes = new List<ISceneChange> { new RegisterInstanceChange(this, document, record) };
            foreach (Entity root in result.Roots)
            {
                Flatten(root, parent, index, changes);
            }
            document.ApplyLocalChanges(changes, "Instantiate Prefab");
            return result.Roots[0];
        }

        private static ulong NextInstanceId(DocumentState state) =>
            state.Instances.Count == 0 ? 1 : state.Instances.Max(i => i.InstanceId) + 1;

        // 部分木を「親 → 子」の順に個別の CreateEntity へ分解する(SceneSync は 1 変更 = 1 entity のため。
        // 子を付けたまま 1 回で挿すと、ランタイムに子が Spawn されない)。
        private static void Flatten(Entity entity, EntityId parent, int index, List<ISceneChange> changes)
        {
            var children = entity.Children.ToList();
            entity.Children.Clear();
            changes.Add(new CreateEntity(entity, parent, index));
            for (int i = 0; i < children.Count; i++)
            {
                Flatten(children[i], entity.Id, i, changes);
            }
        }

        /// <summary>インスタンスの登録/解除だけを行う変更(エンティティの生成は <see cref="CreateEntity"/> が担う)。</summary>
        private sealed class RegisterInstanceChange : ISceneChange
        {
            private readonly PrefabLevelExtension _extension;
            private readonly EntityDocument _document;
            private readonly PrefabInstanceRecord _record;

            public RegisterInstanceChange(
                PrefabLevelExtension extension, EntityDocument document, PrefabInstanceRecord record)
            {
                _extension = extension;
                _document = document;
                _record = record;
            }

            public string Label => "Instantiate Prefab";

            // ランタイムへ送るメッセージは無い(エンティティ側の変更が送られる)。ComponentChanged は
            // SceneSync の TranslateLocal が null を返す = 何も送らない種別。
            public SceneChangeKind Kind => SceneChangeKind.ComponentChanged;

            public EntityId Entity => EntityId.None;

            public void Apply(EntityDocument doc) => _extension.State(_document).Instances.Add(_record);

            public void Invert(EntityDocument doc) => _extension.State(_document).Instances.Remove(_record);
        }
    }
}
