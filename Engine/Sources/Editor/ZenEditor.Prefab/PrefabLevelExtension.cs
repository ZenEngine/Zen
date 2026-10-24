using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// ドキュメント(レベル / Prefab)に Prefab インスタンスを載せる拡張。
    ///
    /// <list type="bullet">
    /// <item><b>Hydrate</b>(読込): ブロブ(参照 + 疎な差分)→ 派生エンティティを実体化してツリーへ挿す</item>
    /// <item><b>Capture</b>(保存直前): 派生ツリーの現状からブロブを作り直す。
    /// この後の永続化は派生を除外するので、ここで退避しそこねた編集は消える</item>
    /// </list>
    ///
    /// <para>
    /// 値の上書きは**編集した時点で「どのパスが上書きか」を記録する**(DocumentState.Overrides)。
    /// 記録が真実で、値の比較ではない ── 値をテンプレートと同じに戻しても、明示的に戻す(<see cref="Revert"/>)まで
    /// 上書きは上書きのまま。比較で導出すると「その値がどの時点のテンプレートに対応しているか」が暗黙になり、
    /// 基準を取り違えた瞬間にテンプレート側の変更が上書きとして焼き付く(削除 → 伝播 → Undo、行が抱えた古い基準 等)。
    /// 記録を通らない経路の編集(スクリプト等)は、書き出しの直前に現行の基準との差分で拾い足す(足すだけ・外さない)。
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

            /// <summary>これまでに採番した InstanceId の最大値(保存される。削除済みの番号を再利用しない)。</summary>
            public ulong InstanceIdHighWater { get; set; }

            /// <summary>再マージで id を引き継ぐための対応表(instance id → TargetRef → id)。</summary>
            public Dictionary<ulong, Dictionary<TargetRef, EntityId>> EntityIds { get; } = new();

            public Dictionary<ulong, Dictionary<TargetRef, ComponentId>> ComponentIds { get; } = new();

            /// <summary>テンプレートを上書きなしで実体化したもの(diff の基準・詳細パネルの "元の値")。</summary>
            public Dictionary<ulong, BaselineSnapshot> Baselines { get; } = new();

            /// <summary>各インスタンスが読んだ Prefab(ネスト含む)。どの保存がどのインスタンスに効くか。</summary>
            public Dictionary<ulong, HashSet<AssetId>> Dependencies { get; } = new();

            /// <summary>
            /// **上書きの記録**(instance id → コンポーネントの TargetRef → 葉のパス)。値の上書きの真実はこれで、
            /// 値とテンプレートの比較ではない。読込でブロブから種をまき、編集の通知で足し、Revert で外す。
            /// </summary>
            public Dictionary<ulong, Dictionary<TargetRef, HashSet<string>>> Overrides { get; } = new();

            /// <summary>
            /// 伝播の時点でドキュメントに居なかった(= レベル側で削除されていた)派生個体(instance id → TargetRef)。
            /// 削除は Undo で戻り得て、戻ってくるのは**削除時点の値**を持った同じ個体 = 今の基準とは対応していない。
            /// 追い付く(RefreshRestored)までは、基準との差分で上書きを拾い足さない(記録だけを信じる)。
            /// </summary>
            public Dictionary<ulong, HashSet<TargetRef>> Detached { get; } = new();

            /// <summary>直近の確定以降に起きた上書きの記録の増減(確定で履歴の位置へ結び付け、Undo/Redo で戻す)。</summary>
            public OverrideDelta Pending { get; set; } = new();

            /// <summary>履歴の位置(確定後の AppliedCount)→ その操作が起こした記録の増減。</summary>
            public Dictionary<int, OverrideDelta> Deltas { get; } = new();

            /// <summary>
            /// 履歴の再生(Undo / Redo / Rollback)で値が戻った派生個体。再生の値は過去の時点のもの(伝播の前のテンプレート値を含みうる)
            /// なので、記録を戻した後に「今のテンプレート + 記録された上書き」で組み直す(<see cref="Rebase"/>)。
            /// </summary>
            public HashSet<EntityId> Replayed { get; } = new();
        }

        /// <summary>上書きの記録の増減 1 単位(= 1 Undo エントリぶん)。</summary>
        private sealed class OverrideDelta
        {
            public List<(ulong Instance, TargetRef Component, string Path)> Added { get; } = new();

            public List<(ulong Instance, TargetRef Component, string Path)> Removed { get; } = new();

            public bool IsEmpty => Added.Count == 0 && Removed.Count == 0;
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
                // 上書きの記録は文書の変更通知で足す(詳細パネル・ギズモ・配置・リモートのすべてが Changed を通る。
                // Docs/Design/SceneEditModel.md)。履歴の Completed は「1 操作ぶんの増減」を Undo/Redo へ結び付ける。
                document.Changed += batch => OnDocumentChanged(document, batch);
                if (_observedHistories.Add(document.Undo))
                {
                    IUndoRedo history = document.Undo;
                    history.Completed += e => OnHistoryCompleted(history, e);
                    history.Changed += () => OnHistoryChanged(history);
                }
            }
            return state;
        }

        // 履歴は複数のドキュメントで共有され得る(本体の履歴は 1 本)ので、購読は履歴ごとに 1 回。
        private readonly HashSet<IUndoRedo> _observedHistories = new(ReferenceEqualityComparer.Instance);

        /// <summary>このドキュメントに配置されている Prefab インスタンス(読み取り専用)。</summary>
        public IReadOnlyList<PrefabInstanceRecord> Instances(EntityDocument document) => State(document).Instances;

        /// <summary>
        /// インスタンスがマージで読んだ Prefab の集合(自身 + ネスト)。Prefab エディタが「自分自身を(間接にでも)
        /// 含む Prefab を置いていないか」を配置直後に確かめるのに使う。未登録なら空。
        /// </summary>
        public IReadOnlySet<AssetId> DependenciesOf(EntityDocument document, ulong instanceId) =>
            State(document).Dependencies.TryGetValue(instanceId, out HashSet<AssetId>? deps)
                ? deps
                : new HashSet<AssetId>();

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
                return new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion };
            }
            try
            {
                var decoded = (PrefabExtensionData)new FieldTaggedSerializer()
                    .DeserializeRuntime(data, typeof(PrefabExtensionData));
                UpgradeFormat(decoded);
                return decoded;
            }
            catch
            {
                // 壊れたブロブは無視(ドキュメントは開ける)
                return new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion };
            }
        }

        /// <summary>
        /// 旧形式(<see cref="PrefabExtensionData.FormatVersion"/> = 0)を現行形へ 1 回だけ揃える。以降の解決経路は現行形だけ。
        /// 旧形式のコンポーネント宛のパスは「所有 Entity のパス」。旧形式が宛先にできたのはテンプレート由来のコンポーネントだけ
        /// (インスタンス側で足したコンポーネントは丸ごと記録されるので、上書き / 削除の宛先にならない)= 定義元は所有 Entity と
        /// 同じ prefab = 所有 Entity のパスから末尾(Entity の id)を落としたものが定義元のスコープ。推測ではなく形式から決まる。
        /// </summary>
        private static void UpgradeFormat(PrefabExtensionData data)
        {
            if (data.FormatVersion >= PrefabExtensionData.CurrentFormatVersion)
            {
                return;
            }
            static string ScopeOfOwnerPath(string ownerPath)
            {
                int slash = ownerPath.LastIndexOf('/');
                return slash < 0 ? string.Empty : ownerPath[..slash];
            }
            foreach (PrefabInstanceRecord instance in data.Instances)
            {
                foreach (PropertyOverrideRecord over in instance.Properties)
                {
                    if (over.ComponentLocalId != 0)
                    {
                        over.Path = ScopeOfOwnerPath(over.Path);
                    }
                }
                foreach (TargetPathRecord removed in instance.RemovedComponents)
                {
                    if (removed.ComponentLocalId != 0)
                    {
                        removed.Path = ScopeOfOwnerPath(removed.Path);
                    }
                }
            }
            data.FormatVersion = PrefabExtensionData.CurrentFormatVersion;
        }

        // ===== 読込 =====

        public void Hydrate(EntityDocument document, byte[]? data)
        {
            DocumentState state = State(document);
            state.Instances.Clear();
            state.EntityIds.Clear();
            state.ComponentIds.Clear();
            state.Baselines.Clear();
            state.Detached.Clear();
            state.Overrides.Clear();
            state.Deltas.Clear();
            state.Pending = new OverrideDelta();
            PrefabExtensionData decoded = Decode(data);
            state.Instances.AddRange(decoded.Instances);
            foreach (PrefabInstanceRecord instance in state.Instances)
            {
                SeedOverrides(state, instance); // 保存されている上書き = 記録の初期値
            }
            state.InstanceIdHighWater = Math.Max(
                decoded.InstanceIdHighWater, state.Instances.Count == 0 ? 0 : state.Instances.Max(i => i.InstanceId));
            ReserveBlobIds(document, state.Instances);

            // 親が別の配置の中の個体(ターゲット型のアンカー)なら、その配置が先に挿さっている必要がある。記録の順は
            // 配置の親子と一致するとは限らないので、挿せるものから挿して、進まなくなるまで繰り返す。
            var pending = new List<(PrefabInstanceRecord Instance, List<Entity> Roots)>();
            foreach (PrefabInstanceRecord instance in state.Instances)
            {
                PrefabMergeResult result = Merge(document, instance, state);
                foreach (Entity root in result.Roots)
                {
                    root.FolderPath = EntityFolderPath.Normalize(instance.FolderPath);
                }
                pending.Add((instance, result.Roots.ToList()));
                // 記録のパスを今の規則へ揃える(読み込みの直後 = 履歴がまだ無い時点。保存時に揃えると、その後の Undo の記録の
                // パスと食い違う)。合成済みの値で、旧形式の位置の記録が実際に要素へ当たったかを確かめてから移す。
                if (state.Overrides.TryGetValue(instance.InstanceId, out Dictionary<TargetRef, HashSet<string>>? seeded))
                {
                    var components = new Dictionary<TargetRef, ComponentInstance>();
                    CollectDerivedComponents(result.Roots, components);
                    foreach ((TargetRef target, HashSet<string> paths) in seeded)
                    {
                        if (components.TryGetValue(target, out ComponentInstance? merged))
                        {
                            CanonicalizePaths(paths, merged.Type, merged.Values);
                        }
                    }
                }
            }
            // 同じ親への配置は同時に挿せるようになる(親が同じ)ので、1 巡ぶんを保存位置の昇順に挿す = 記録の順
            // (作った順)と兄弟の並びが違っていても、保存前の並びに戻る。
            while (pending.Count > 0)
            {
                var ready = new List<(PrefabInstanceRecord Instance, List<Entity> Roots, IList<Entity> Siblings)>();
                for (int i = 0; i < pending.Count; i++)
                {
                    if (ResolveSiblings(document, pending[i].Instance.Parent) is { } siblings)
                    {
                        ready.Add((pending[i].Instance, pending[i].Roots, siblings));
                        pending.RemoveAt(i--);
                    }
                }
                if (ready.Count == 0)
                {
                    break;
                }
                foreach ((PrefabInstanceRecord instance, List<Entity> roots, IList<Entity> siblings) in ready.OrderBy(r => r.Instance.Index))
                {
                    for (int k = 0; k < roots.Count; k++)
                    {
                        siblings.Insert(Math.Clamp(instance.Index + k, 0, siblings.Count), roots[k]); // 複数ルートは並びどおり
                    }
                }
            }
            foreach ((PrefabInstanceRecord instance, List<Entity> roots) in pending)
            {
                // 親が見つからない(消えた / 壊れた記録)= ルートへ置く(個体を失わない)。
                SerializationDiagnostics.WarnOnce(
                    $"prefab-anchor:{instance.InstanceId}",
                    $"Prefab 配置 {instance.InstanceId} の親が見つからないため、ルートに置きました");
                foreach (Entity root in roots)
                {
                    document.Asset.Entities.Insert(Math.Clamp(instance.Index, 0, document.Asset.Entities.Count), root);
                }
            }
        }

        private PrefabMergeResult Merge(EntityDocument document, PrefabInstanceRecord instance, DocumentState state)
        {
            state.EntityIds.TryGetValue(instance.InstanceId, out Dictionary<TargetRef, EntityId>? previousEntities);
            state.ComponentIds.TryGetValue(instance.InstanceId, out Dictionary<TargetRef, ComponentId>? previousComponents);

            PrefabMergeResult result = new PrefabMerger(_source, _entities).Materialize(
                // 派生個体は保存されないのでセッション専用の番号空間から採る(保存される採番上限を押し上げない)。
                instance, document.AllocateDerivedEntityId, document.AllocateDerivedComponentId,
                previousEntities, previousComponents);

            state.EntityIds[instance.InstanceId] = result.EntityIds;
            state.ComponentIds[instance.InstanceId] = result.ComponentIds;
            state.Dependencies[instance.InstanceId] = result.Dependencies;
            ApplyFolders(instance, result);

            // ベースライン(上書き無しのテンプレート)は**マージした瞬間に固定する**。
            // 遅延計算にすると、テンプレートが差し替わった後に基準が作られ、テンプレート側の変更が
            // 「インスタンスの上書き」として diff に焼き付いてしまう(= 更新が届かない)。
            state.Baselines[instance.InstanceId] = BuildBaseline(instance);
            return result;
        }

        // フォルダ: 配置ルートの所属は配置の記録(テンプレートのルートの所属は持ち込まない)、派生個体は項目ごとの上書き。
        private static void ApplyFolders(PrefabInstanceRecord instance, PrefabMergeResult result)
        {
            foreach (Entity root in result.Roots)
            {
                root.FolderPath = EntityFolderPath.Normalize(instance.FolderPath);
            }
            if (instance.EntityFolders.Count == 0)
            {
                return;
            }
            var entities = new Dictionary<TargetRef, Entity>();
            foreach (Entity root in result.Roots)
            {
                CollectDerived(root, entities, new Dictionary<TargetRef, ComponentInstance>());
            }
            foreach (EntityFolderOverrideRecord over in instance.EntityFolders)
            {
                if (!entities.TryGetValue(new TargetRef(over.Path), out Entity? entity))
                {
                    continue; // 宛先がテンプレートから消えた —— 記録は保存で持ち越す(相手が戻れば再び効く)
                }
                if (over.HasFolderPath && !result.Roots.Contains(entity))
                {
                    entity.FolderPath = EntityFolderPath.Normalize(over.FolderPath);
                }
                if (over.HasChildFolders)
                {
                    entity.ChildFolders.Clear();
                    entity.ChildFolders.AddRange(over.ChildFolders.Select(EntityFolderPath.Normalize).Where(path => path.Length > 0));
                }
            }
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

        // 配置の挿し先(兄弟の列)。見つからなければ null(親がまだ挿さっていない / 消えた)。
        // Hydrate 時点では索引が未構築(EntityDocument は seed → 拡張 → 索引の順)なので、木を直接辿る。
        private static IList<Entity>? ResolveSiblings(EntityDocument document, AnchorRef anchor) => anchor.Kind switch
        {
            AnchorKind.Persisted => FindById(document.Asset.Entities, new EntityId(anchor.PersistedEntityId))?.Children,
            AnchorKind.Target => FindByIdentity(document.Asset.Entities, anchor.Target.Path)?.Children,
            _ => document.Asset.Entities,
        };

        // 派生個体を identity(インスタンスの連鎖 + 元要素 = PrefabLink の IdentityEntityPath)で引く。
        private static Entity? FindByIdentity(IEnumerable<Entity> entities, string identityPath)
        {
            foreach (Entity entity in entities)
            {
                if (entity.DerivedFrom is IDerivedIdentity derived
                    && string.Equals(derived.IdentityEntityPath, identityPath, StringComparison.Ordinal))
                {
                    return entity;
                }
                if (FindByIdentity(entity.Children, identityPath) is { } found)
                {
                    return found;
                }
            }
            return null;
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
            if (state.Instances.Count == 0 && state.InstanceIdHighWater == 0)
            {
                return null;
            }

            // インスタンスが 0 個でも、採番上限が残っていればブロブは書く(全部消して保存した後の再利用を防ぐ)。
            var data = new PrefabExtensionData
            {
                FormatVersion = PrefabExtensionData.CurrentFormatVersion,
                InstanceIdHighWater = state.InstanceIdHighWater,
            };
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
                FolderPath = instance.FolderPath,
            };

            // 配置(親/位置)は現状から取り直す(Outliner で動かされていても追従する)。
            if (liveRoots.Count > 0)
            {
                (AnchorRef anchor, int index) = Locate(document, liveRoots[0]);
                captured.ParentEntityId = anchor.Kind == AnchorKind.Persisted ? anchor.PersistedEntityId : 0;
                captured.ParentTargetPath = anchor.Kind == AnchorKind.Target ? anchor.Target.Path : string.Empty;
                captured.Index = index;
                captured.FolderPath = liveRoots[0].FolderPath;
            }

            // コンポーネントのキーは所有 Entity を含まないので、所有 Entity は木(派生マーカ)から引く。
            Dictionary<TargetRef, TargetRef> liveOwners = OwnersOf(liveEntities);
            Dictionary<TargetRef, TargetRef> baselineOwners = OwnersOf(baselineEntities);

            // ① 値の上書き = **記録されているパスの現在値**(葉の粒度)。値がテンプレートと同じでも上書きは上書き。
            DocumentState state = State(document);
            // 前回保存した記録(宛先が解決できない上書きを値ごと持ち越すため)。キーは記録どおりのパスと、今の規則へ揃えたパスの両方。
            var previousRecords = new Dictionary<(TargetRef, string), PropertyOverrideRecord>();
            foreach (PropertyOverrideRecord previous in instance.Properties)
            {
                previousRecords.TryAdd((previous.Target, previous.Field), previous);
                if (liveComponents.TryGetValue(previous.Target, out ComponentInstance? owner)
                    && FieldPath.Canonicalize(_entities.Registry, owner.Type, previous.Field) is { } canonical)
                {
                    previousRecords.TryAdd((previous.Target, canonical), previous);
                }
            }
            state.Detached.TryGetValue(instance.InstanceId, out HashSet<TargetRef>? detached);
            foreach ((TargetRef target, ComponentInstance live) in liveComponents)
            {
                if (!baselineComponents.TryGetValue(target, out ComponentInstance? template))
                {
                    continue; // テンプレートに無い = 追加コンポーネント(② で拾う)
                }
                HashSet<string> paths = PathsOf(state, instance.InstanceId, target);
                CanonicalizePaths(paths, live.Type, live.Values);
                // 記録を通らなかった編集を拾い足す(足すだけ)。削除から戻って未だ追い付いていない個体は、値が今の基準に
                // 対応していないので比べない(比べるとテンプレート側の変更ぶんが上書きとして焼き付く)。
                if (detached == null || !liveOwners.TryGetValue(target, out TargetRef liveOwner) || !detached.Contains(liveOwner))
                {
                    foreach (FieldPath.Override over in FieldPath.Diff(
                        _entities.Registry, live.Type, template.Values, live.Values))
                    {
                        paths.Add(over.Path);
                    }
                }
                CanonicalizePaths(paths, live.Type, live.Values);
                foreach (string path in paths.OrderBy(p => p, StringComparer.Ordinal))
                {
                    if (!FieldPath.TryGet(_entities.Registry, live.Type, live.Values, path, out PropertyValue value, out _))
                    {
                        // 宛先が消えた(型が変わった等)。前回保存した記録をそのまま持ち越す(値ごと保存し続ける)= 構造が戻れば再び効く。
                        // ここで落とすと、テンプレート側を一時的に変えただけで上書きの値が保存から消え、戻しても復元できない。
                        if (previousRecords.TryGetValue((target, path), out PropertyOverrideRecord? unresolved))
                        {
                            captured.Properties.Add(unresolved);
                        }
                        continue;
                    }
                    captured.Properties.Add(new PropertyOverrideRecord
                    {
                        Path = target.Path,
                        ComponentLocalId = target.ComponentLocalId,
                        Field = path,
                        ValueJson = PropertyValueJson.Export(value),
                    });
                }
            }
            // 今ドキュメントに居ないコンポーネント(個体ごと削除中)の上書きは、直前の記録をそのまま持ち越す。
            // 落とすと、Undo で個体が戻る前に保存 / 伝播が挟まっただけで上書きの値が失われる。
            foreach (PropertyOverrideRecord previous in instance.Properties)
            {
                if (!liveComponents.ContainsKey(previous.Target))
                {
                    captured.Properties.Add(previous);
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
                if (baselineOwners.TryGetValue(target, out TargetRef baselineOwner) && liveEntities.ContainsKey(baselineOwner))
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
                // 位置は**このインスタンスの子だけを数えた**並び(別の配置 = 独立したインスタンスは数えない)。実体化(Merge)は
                // 別の配置が居ない木へ挿し、別の配置は後から自分の記録の位置へ挿さるので、数えると並びがずれる。
                int ownIndex = 0;
                for (int i = 0; i < live.Children.Count; i++)
                {
                    Entity child = live.Children[i];
                    if (IsOtherPlacement(child, instance.InstanceId))
                    {
                        continue;
                    }
                    if (child.DerivedFrom == null)
                    {
                        captured.AddedEntities.Add(new AddedEntityRecord
                        {
                            ParentPath = target.Path,
                            Index = ownIndex,
                            Entity = CaptureEntity(child),
                        });
                    }
                    ownIndex++;
                }
            }

            // ⑤ フォルダ(派生個体の所属 / 子の空フォルダ): テンプレートと違う項目だけ(項目ごと = 変えていない項目には更新が届く)。
            //    配置ルートの所属は captured.FolderPath が持つ。
            foreach ((TargetRef target, Entity live) in liveEntities)
            {
                if (!baselineEntities.TryGetValue(target, out Entity? template))
                {
                    continue;
                }
                bool isRoot = liveRoots.Contains(live);
                bool folderDiffers = !isRoot && !string.Equals(live.FolderPath, template.FolderPath, StringComparison.Ordinal);
                bool childFoldersDiffer = !live.ChildFolders.SequenceEqual(template.ChildFolders, StringComparer.Ordinal);
                if (folderDiffers || childFoldersDiffer)
                {
                    captured.EntityFolders.Add(new EntityFolderOverrideRecord
                    {
                        Path = target.Path,
                        HasFolderPath = folderDiffers,
                        FolderPath = folderDiffers ? live.FolderPath : string.Empty,
                        HasChildFolders = childFoldersDiffer,
                        ChildFolders = childFoldersDiffer ? live.ChildFolders.ToList() : new List<string>(),
                    });
                }
            }

            // ④ 宛先が**テンプレートから消えている**構造の記録は、直前の記録をそのまま持ち越す(値の上書きと同じ扱い)。
            // 現状(ドキュメントの木)からは作り直せない —— 宛先が居ないので実体化されておらず、木に現れない。ここで落とすと、
            // テンプレート側で個体を消して戻しただけで、インスタンス側の追加 / 削除が黙って失われる。
            // 「このインスタンスが自分で消した」宛先(基準には居る)は対象外 = 現状が正(消した個体の下の追加は一緒に消えている)。
            foreach (AddedComponentRecord previous in instance.AddedComponents)
            {
                if (!baselineEntities.ContainsKey(new TargetRef(previous.Path)))
                {
                    captured.AddedComponents.Add(previous);
                }
            }
            foreach (AddedEntityRecord previous in instance.AddedEntities)
            {
                if (!string.IsNullOrEmpty(previous.ParentPath) && !baselineEntities.ContainsKey(new TargetRef(previous.ParentPath)))
                {
                    captured.AddedEntities.Add(previous);
                }
            }
            foreach (TargetPathRecord previous in instance.RemovedEntities)
            {
                if (!baselineEntities.ContainsKey(previous.ToTarget()))
                {
                    captured.RemovedEntities.Add(previous);
                }
            }
            foreach (TargetPathRecord previous in instance.RemovedComponents)
            {
                if (!baselineComponents.ContainsKey(previous.ToTarget()))
                {
                    captured.RemovedComponents.Add(previous);
                }
            }
            foreach (EntityFolderOverrideRecord previous in instance.EntityFolders)
            {
                if (!baselineEntities.ContainsKey(new TargetRef(previous.Path)))
                {
                    captured.EntityFolders.Add(previous);
                }
            }

            return captured;
        }

        /// <summary>派生コンポーネントのキー → 所有 Entity のキー(コンポーネントのキーは所有 Entity を含まない)。</summary>
        private static Dictionary<TargetRef, TargetRef> OwnersOf(Dictionary<TargetRef, Entity> entities)
        {
            var owners = new Dictionary<TargetRef, TargetRef>();
            foreach ((TargetRef target, Entity entity) in entities)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    if (component.DerivedFrom is PrefabLink link)
                    {
                        owners[link.Target] = target;
                    }
                }
            }
            return owners;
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
            // 派生個体の親は **ドキュメントのスコープからの全経路**(インスタンス id + 元要素)で指す。Target だけ
            // (インスタンス id 抜き)だと、どの配置の個体か決まらない(cook の MaterializeLevel も全経路で引く)。
            return parent.DerivedFrom is IDerivedIdentity derived
                ? (AnchorRef.ForTarget(new TargetRef(derived.IdentityEntityPath)), index)
                : (AnchorRef.ForPersisted(parentId.Value), index);
        }

        private ComponentRecord CaptureComponent(ComponentInstance component) => new()
        {
            Id = component.Id.Value,
            TypeName = component.Type.Name,
            Fields = StructValueTaggedCodec.Encode(component.Type, component.Values, _entities.Registry),
        };

        // インスタンス側で追加した個体を記録へ起こす。その下に置かれた**別の配置**(派生個体)は含めない —— 別の配置は
        // 自分の記録が運ぶ。含めると、読み込み / 複製で同じ木が「追加個体」としても実体化されて二重になる。
        private EntityRecord CaptureEntity(Entity entity)
        {
            var record = new EntityRecord
            {
                Id = entity.Id.Value, Name = entity.Name, Visible = entity.Visible, FolderPath = entity.FolderPath,
                ChildFolders = entity.ChildFolders.ToList(),
            };
            foreach (ComponentInstance component in entity.Components)
            {
                record.Components.Add(CaptureComponent(component));
            }
            foreach (Entity child in entity.Children.Where(c => c.DerivedFrom == null))
            {
                record.Children.Add(CaptureEntity(child));
            }
            return record;
        }

        /// <summary>このインスタンスとは別の配置(独立したインスタンス)の個体か。</summary>
        private static bool IsOtherPlacement(Entity entity, ulong instanceId) =>
            entity.DerivedFrom is PrefabLink link && link.InstanceId != instanceId;

        // ===== 上書きの記録 =====

        /// <summary>上書きの記録が変わった(詳細パネルの変更マークを引き直す合図)。</summary>
        public event Action<EntityDocument>? OverridesChanged;

        private static HashSet<string> PathsOf(DocumentState state, ulong instanceId, TargetRef component)
        {
            if (!state.Overrides.TryGetValue(instanceId, out Dictionary<TargetRef, HashSet<string>>? components))
            {
                components = state.Overrides[instanceId] = new Dictionary<TargetRef, HashSet<string>>();
            }
            if (!components.TryGetValue(component, out HashSet<string>? paths))
            {
                paths = components[component] = new HashSet<string>(StringComparer.Ordinal);
            }
            return paths;
        }

        /// <summary>
        /// 記録のパスを今の規則の形へ揃える(alias → 現行名、固定スロットでない配列の要素 → 配列全体)。配列全体の上書きの内側の記録は
        /// 外側に含まれるので落とす。旧形式の <c>_items[0]</c>(長さが同じ配列を位置で上書きしていた)は、読み込んだ見た目のまま
        /// 配列全体の上書きへ移る(以後テンプレートの配列の変更はこのインスタンスへ届かない = 位置で別の要素へ当たるよりは安全)。
        /// 解決できないパス(宛先が消えた)はそのまま残す(保存で持ち越す)。
        /// </summary>
        private void CanonicalizePaths(HashSet<string> paths, ZnClass type, StructValue values)
        {
            foreach (string path in paths.ToList())
            {
                // 宛先が今の値で解決できる記録だけを移す(旧形式の `_items[2]` がテンプレートの縮んだ配列に当たらなかったなら、
                // 配列全体へ移すと上書きの値が消える = 移さずに残し、保存で値ごと持ち越す)。
                if (FieldPath.Canonicalize(_entities.Registry, type, path) is { } canonical && canonical != path
                    && FieldPath.TryGet(_entities.Registry, type, values, path, out _, out _))
                {
                    paths.Remove(path);
                    paths.Add(canonical);
                }
            }
            foreach (string path in paths.ToList())
            {
                // 内側の記録を外側(配列全体など)へ吸収する。ただし今の値に当たらない記録は吸収しない(外側へ移したものとは
                // 別の値を持っている = 保存で前回の記録として値ごと持ち越す)。
                if (paths.Any(other => other != path && FieldPath.IsSameOrInside(path, other))
                    && FieldPath.TryGet(_entities.Registry, type, values, path, out _, out _))
                {
                    paths.Remove(path);
                }
            }
        }

        /// <summary>合成した木の派生コンポーネント(定義元の TargetRef → コンポーネント)。</summary>
        private static void CollectDerivedComponents(IEnumerable<Entity> entities, Dictionary<TargetRef, ComponentInstance> components)
        {
            foreach (Entity entity in entities)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    if (component.DerivedFrom is PrefabLink link)
                    {
                        components.TryAdd(link.Target, component);
                    }
                }
                CollectDerivedComponents(entity.Children, components);
            }
        }

        private static void SeedOverrides(DocumentState state, PrefabInstanceRecord instance)
        {
            foreach (PropertyOverrideRecord over in instance.Properties)
            {
                PathsOf(state, instance.InstanceId, over.Target).Add(over.Field);
            }
        }

        /// <summary>
        /// このコンポーネントの <paramref name="path"/>(またはその内側)が上書きとして記録されているか。
        /// 配列まるごとの上書き(<c>_items</c>)の内側の要素行(<c>_items[0]</c>)も上書き扱い。
        /// </summary>
        public bool IsOverridden(EntityDocument document, PrefabLink component, string path) =>
            State(document).Overrides.TryGetValue(component.InstanceId, out Dictionary<TargetRef, HashSet<string>>? components)
            && components.TryGetValue(component.Target, out HashSet<string>? paths)
            && paths.Any(recorded => FieldPath.IsSameOrInside(recorded, path) || FieldPath.IsSameOrInside(path, recorded));

        /// <summary>
        /// 上書きを外す("Revert to Prefab")。<paramref name="writeBack"/> は値をテンプレート値へ書き戻す本体で、
        /// 呼び出し側(詳細パネル)が持つ ── 値の書き込みは Undo に載るので、記録の増減もその Undo エントリへ結び付く。
        /// 値が既にテンプレートと同じで書き込みが起きなかった場合は、記録だけを外す 1 操作("Revert to Prefab")を履歴に積む。
        /// </summary>
        public void Revert(EntityDocument document, PrefabLink component, string path, Action writeBack)
        {
            DocumentState state = State(document);
            bool removed = false;
            if (state.Overrides.TryGetValue(component.InstanceId, out Dictionary<TargetRef, HashSet<string>>? components)
                && components.TryGetValue(component.Target, out HashSet<string>? paths))
            {
                foreach (string recorded in paths.Where(p => FieldPath.IsSameOrInside(p, path)).ToList())
                {
                    paths.Remove(recorded);
                    state.Pending.Removed.Add((component.InstanceId, component.Target, recorded));
                    removed = true;
                }
            }

            // 外す前の上書きの値(記録だけが外れる Revert を Undo したとき、その値へ戻すため。値はその後の伝播で
            // テンプレートの値へ揃えられている可能性がある)。
            List<(string Path, PropertyValue Value)> removedValues = new();
            (Entity Entity, ComponentInstance Component)? owner = FindDerivedComponent(document, component);
            if (removed && owner is { } found)
            {
                foreach ((ulong instanceId, TargetRef target, string recorded) in state.Pending.Removed)
                {
                    if (instanceId != component.InstanceId || target != component.Target)
                    {
                        continue;
                    }
                    if (FieldPath.TryGet(_entities.Registry, found.Component.Type, found.Component.Values, recorded, out PropertyValue value, out _))
                    {
                        removedValues.Add((recorded, value.Clone()));
                    }
                }
            }

            int appliedBefore = document.Undo.AppliedCount;
            uint revisionBefore = document.Revision;
            writeBack();
            bool wrote = document.Undo.AppliedCount != appliedBefore || document.Revision != revisionBefore;
            if (!wrote && removed)
            {
                // 値が既にテンプレートと同じで書き込みが起きなかった。記録だけが外れたが、これも文書の変更(保存内容が変わる)
                // なので、未保存にし、Undo できる 1 操作として履歴に積む(トランザクションの中ならその単位へ入る = 空の記録として
                // 消えない)。積むと履歴の Completed が出るので、記録の増減(Pending)はその位置へ結び付き、ライブ伝播も走る。
                // Undo は外す前の上書きの値へ戻す(その間の伝播で値がテンプレートへ揃っていても、上書きの値が戻る)。
                document.MarkDirty();
                document.Undo.Record(new RevertRecordChange(this, document, component, removedValues));
            }
            else if (!wrote)
            {
                state.Pending = new OverrideDelta(); // 何も変わっていない
            }
            if (removed)
            {
                OverridesChanged?.Invoke(document);
            }
        }

        /// <summary>
        /// 値を書かなかった Revert(記録だけが外れる)の履歴の 1 操作。値の書き戻しは再生の本体で(同じ単位の他の変更と
        /// 再生の順序どおりに)行い、文書の観測者への通知(派生の変更)だけを再生後の通知(<see cref="IUndoChangeNotification"/>)へ
        /// 分ける ── 観測者の例外を「モデルの復元失敗」として履歴を止めない。通知は Completed(記録の戻し → Rebase)より先に来る。
        /// </summary>
        private sealed class RevertRecordChange(
            PrefabLevelExtension owner, EntityDocument document, PrefabLink component,
            IReadOnlyList<(string Path, PropertyValue Value)> removedValues)
            : IUndoChange, IUndoChangeNotification
        {
            /// <summary>直前の再生で書いた値(通知で観測者へ出すまでの間だけ持つ)。</summary>
            private SetComponentValuesChange? _replayed;

            public string Label => "Revert to Prefab";
            public bool AffectsContent => true;

            public void Undo()
            {
                // 外す前の上書きの値へ戻す(その間の伝播で値がテンプレートへ揃っていても、上書きの値が戻る)。
                document.MarkDirty();
                _replayed = owner.ApplyValuesSilently(document, component, removedValues.Select(v => (v.Path, (PropertyValue?)v.Value)));
            }

            public void Redo()
            {
                document.MarkDirty();
                _replayed = owner.ApplyValuesSilently(document, component,
                    removedValues.Select(v => (v.Path, owner.TemplateValueAt(document, component, v.Path))));
            }

            public void NotifyApplied(UndoOrigin origin)
            {
                if (_replayed is { } replayed)
                {
                    _replayed = null;
                    document.PublishDerivedChanges(new ISceneChange[] { replayed });
                }
            }
        }

        /// <summary>派生コンポーネント(インスタンスと定義元の TargetRef)を文書から探す。</summary>
        private static (Entity Entity, ComponentInstance Component)? FindDerivedComponent(EntityDocument document, PrefabLink component)
        {
            foreach (Entity entity in document.Index.Entities)
            {
                foreach (ComponentInstance candidate in entity.Components)
                {
                    if (candidate.DerivedFrom is PrefabLink link && link.InstanceId == component.InstanceId && link.Target == component.Target)
                    {
                        return (entity, candidate);
                    }
                }
            }
            return null;
        }

        /// <summary>今のテンプレートでのパスの値(無ければ null)。</summary>
        private PropertyValue? TemplateValueAt(EntityDocument document, PrefabLink component, string path) =>
            State(document).Baselines.TryGetValue(component.InstanceId, out BaselineSnapshot? baseline)
            && baseline.Components.TryGetValue(component.Target, out ComponentInstance? template)
            && FieldPath.TryGet(_entities.Registry, template.Type, template.Values, path, out PropertyValue value, out _)
                ? value.Clone()
                : null;

        /// <summary>
        /// 派生コンポーネントのパスへ値を書く(Undo に積まない・観測者へはまだ通知しない)。書いた変更を返す(書かなければ null)。
        /// 値が null のパスは触らない。
        /// </summary>
        private SetComponentValuesChange? ApplyValuesSilently(
            EntityDocument document, PrefabLink component, IEnumerable<(string Path, PropertyValue? Value)> values)
        {
            if (FindDerivedComponent(document, component) is not { } found)
            {
                return null;
            }
            var next = (StructValue)found.Component.Values.Clone();
            bool changed = false;
            foreach ((string path, PropertyValue? value) in values)
            {
                if (value != null && FieldPath.TrySet(_entities.Registry, found.Component.Type, next, path, value.Clone()))
                {
                    changed = true;
                }
            }
            if (!changed || PropertyValueComparer.Equal(next, found.Component.Values))
            {
                return null;
            }
            var change = new SetComponentValuesChange(found.Entity.Id, found.Component, next);
            change.Apply(document);
            return change;
        }

        private void OnDocumentChanged(EntityDocument document, SceneChangeBatch batch)
        {
            if (batch.FromDerived) // 伝播そのもの(テンプレート由来の変更)は上書きではない
            {
                return;
            }
            if (batch.FromHistory)
            {
                // 履歴の再生は新しい編集ではない: 値は過去の時点のもの(伝播の前のテンプレート値を含みうる)なので、今の基準との差を
                // 上書きとして拾うと、編集していないフィールドまで上書きとして焼き付く。記録は Completed で履歴の増減から戻し、
                // 値はそのあと今のテンプレート + 記録で組み直す(Rebase)。
                if (_states.TryGetValue(document, out DocumentState? replayState))
                {
                    replayState.Replayed.UnionWith(batch.Changes.Select(change => change.Entity));
                }
                return;
            }
            RecordEdits(document, batch.Changes.Select(change => change.Entity).ToList());
        }

        /// <summary>
        /// 編集された個体について、今テンプレートと違っているパスを上書きとして記録する。個体の値は「テンプレート +
        /// 記録済みの上書き」に保たれている(伝播が揃える)ので、編集の直後に違っているパス = 今編集されたパス。
        /// </summary>
        private void RecordEdits(EntityDocument document, IReadOnlyList<EntityId> entities)
        {
            if (!_states.TryGetValue(document, out DocumentState? state))
            {
                return;
            }
            bool added = false;
            foreach (EntityId id in entities.Distinct())
            {
                if (!document.Index.TryGetEntity(id, out Entity entity)
                    || entity.DerivedFrom is not PrefabLink link
                    || !state.Baselines.TryGetValue(link.InstanceId, out BaselineSnapshot? baseline)
                    || (state.Detached.TryGetValue(link.InstanceId, out HashSet<TargetRef>? detached)
                        && detached.Contains(link.Target)))
                {
                    continue;
                }
                foreach (ComponentInstance component in entity.Components)
                {
                    if (component.DerivedFrom is not PrefabLink componentLink
                        || !baseline.Components.TryGetValue(componentLink.Target, out ComponentInstance? template))
                    {
                        continue;
                    }
                    HashSet<string> paths = PathsOf(state, link.InstanceId, componentLink.Target);
                    foreach (FieldPath.Override over in FieldPath.Diff(
                        _entities.Registry, component.Type, template.Values, component.Values))
                    {
                        if (paths.Add(over.Path))
                        {
                            state.Pending.Added.Add((link.InstanceId, componentLink.Target, over.Path));
                            added = true;
                        }
                    }
                }
            }
            if (added)
            {
                OverridesChanged?.Invoke(document);
            }
        }

        // 1 操作ぶんの記録の増減を履歴の位置へ結び付け、Undo/Redo で一緒に戻す(上書きした → Ctrl+Z で上書きも消える)。
        private void OnHistoryCompleted(IUndoRedo history, UndoCompletedEventArgs e)
        {
            foreach ((EntityDocument document, DocumentState state) in _states.ToList())
            {
                if (!ReferenceEquals(document.Undo, history))
                {
                    continue;
                }
                int applied = history.AppliedCount;
                OverrideDelta pending = state.Pending;
                state.Pending = new OverrideDelta();
                bool changed = false;
                switch (e.Origin)
                {
                    case UndoOrigin.Edit:
                        foreach (int stale in state.Deltas.Keys.Where(key => key >= applied).ToList())
                        {
                            state.Deltas.Remove(stale); // 上書きされた Redo 枝
                        }
                        if (!pending.IsEmpty)
                        {
                            state.Deltas[applied] = pending;
                        }
                        break;
                    case UndoOrigin.Rollback:
                        changed = Apply(state, pending, forward: false); // 取り消されたジェスチャ = 無かったことに
                        break;
                    case UndoOrigin.Undo:
                        changed = state.Deltas.TryGetValue(applied + 1, out OverrideDelta? undone)
                            && Apply(state, undone, forward: false);
                        break;
                    case UndoOrigin.Redo:
                        changed = state.Deltas.TryGetValue(applied, out OverrideDelta? redone)
                            && Apply(state, redone, forward: true);
                        break;
                }
                if (e.Origin != UndoOrigin.Edit)
                {
                    Rebase(document, state);
                }
                state.Replayed.Clear();
                if (changed)
                {
                    OverridesChanged?.Invoke(document);
                }
            }
        }

        /// <summary>
        /// 履歴が閉じたが Completed が出なかった(値だけの記録が A → B → A と戻って空になり、履歴から消えた)。その操作の途中で
        /// 足した記録(Pending)は結び付ける先が無いので取り消す(値が元に戻った = 編集は無かった。SceneEditModel.md の A → B → A)。
        /// 残すと次の別の操作の Undo に混ざる。
        /// </summary>
        private void OnHistoryChanged(IUndoRedo history)
        {
            if (history.IsComposing)
            {
                return; // ジェスチャの途中(確定 / 取り消しで Completed が来る)
            }
            foreach ((EntityDocument document, DocumentState state) in _states.ToList())
            {
                if (!ReferenceEquals(document.Undo, history) || state.Pending.IsEmpty)
                {
                    continue;
                }
                OverrideDelta dropped = state.Pending;
                state.Pending = new OverrideDelta();
                if (Apply(state, dropped, forward: false))
                {
                    OverridesChanged?.Invoke(document);
                }
            }
        }

        /// <summary>
        /// 履歴の再生で値が戻った派生個体を「今のテンプレート + 記録された上書き」で組み直す。記録されたパスは再生後の値を使い、
        /// それ以外は今のテンプレートの値へ揃える(伝播の後の Undo で、編集していないフィールドが古いテンプレート値へ戻らない)。
        /// 組み直しは派生の変更(Undo に積まない・dirty にしない)。
        /// </summary>
        private void Rebase(EntityDocument document, DocumentState state)
        {
            var changes = new List<ISceneChange>();
            foreach (EntityId id in state.Replayed)
            {
                if (!document.Index.TryGetEntity(id, out Entity entity)
                    || entity.DerivedFrom is not PrefabLink link
                    || !state.Baselines.TryGetValue(link.InstanceId, out BaselineSnapshot? baseline)
                    || (state.Detached.TryGetValue(link.InstanceId, out HashSet<TargetRef>? detached) && detached.Contains(link.Target)))
                {
                    continue;
                }
                foreach (ComponentInstance component in entity.Components)
                {
                    if (component.DerivedFrom is not PrefabLink componentLink
                        || !baseline.Components.TryGetValue(componentLink.Target, out ComponentInstance? template))
                    {
                        continue;
                    }
                    var rebased = (StructValue)template.Values.Clone();
                    foreach (string path in PathsOf(state, link.InstanceId, componentLink.Target))
                    {
                        if (FieldPath.TryGet(_entities.Registry, component.Type, component.Values, path, out PropertyValue value, out _))
                        {
                            _ = FieldPath.TrySet(_entities.Registry, component.Type, rebased, path, value.Clone());
                        }
                    }
                    if (!PropertyValueComparer.Equal(rebased, component.Values))
                    {
                        changes.Add(new SetComponentValuesChange(entity.Id, component, rebased));
                    }
                }
            }
            if (changes.Count > 0)
            {
                document.ApplyDerivedChanges(changes);
            }
        }

        private static bool Apply(DocumentState state, OverrideDelta delta, bool forward)
        {
            bool changed = false;
            foreach ((ulong instance, TargetRef component, string path) in forward ? delta.Added : delta.Removed)
            {
                changed |= PathsOf(state, instance, component).Add(path);
            }
            foreach ((ulong instance, TargetRef component, string path) in forward ? delta.Removed : delta.Added)
            {
                changed |= PathsOf(state, instance, component).Remove(path);
            }
            return changed;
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
            _source.Invalidate(savedPrefab); // 次の Load(= 下の再マージ)で読み直す
            Refresh(document, state, affected);
        }

        /// <summary>
        /// 削除されていた派生個体が Undo で戻ってきたら、テンプレートの現状へ追い付かせる(削除中に起きた伝播は
        /// その個体に届いていない)。戻っていなければ何もしない。呼ぶのは編集の通知を受けた側
        /// (<see cref="PrefabInstanceService"/>)で、通知の配信が終わってから。
        /// </summary>
        public void RefreshRestored(EntityDocument document)
        {
            DocumentState state = State(document);
            if (state.Detached.Count == 0)
            {
                return;
            }
            var restored = new List<PrefabInstanceRecord>();
            foreach (PrefabInstanceRecord instance in state.Instances)
            {
                if (!state.Detached.TryGetValue(instance.InstanceId, out HashSet<TargetRef>? detached))
                {
                    continue;
                }
                var liveEntities = new Dictionary<TargetRef, Entity>();
                CollectLive(document, instance.InstanceId, liveEntities, new(), new());
                if (detached.Any(liveEntities.ContainsKey))
                {
                    restored.Add(instance);
                }
            }
            if (restored.Count != 0)
            {
                Refresh(document, state, restored);
            }
        }

        private void Refresh(EntityDocument document, DocumentState state, List<PrefabInstanceRecord> affected)
        {
            // ① 現在の上書きを取り込む(古いベースライン基準)。
            var refreshed = new List<PrefabInstanceRecord>();
            foreach (PrefabInstanceRecord instance in affected)
            {
                PrefabInstanceRecord captured = CaptureInstance(document, instance);
                RememberDetached(document, state, instance.InstanceId);
                int index = state.Instances.IndexOf(instance);
                state.Instances[index] = captured;
                refreshed.Add(captured);
            }

            // ②③④ 基準を固定し直して再マージ → 差分だけ適用(対象外のインスタンスの基準には触れない)。
            var changes = new List<ISceneChange>();
            foreach (PrefabInstanceRecord instance in refreshed)
            {
                PrefabMergeResult merged = Merge(document, instance, state);
                changes.AddRange(DiffAgainstLive(document, instance, merged));
            }
            document.ApplyDerivedChanges(changes);
        }

        /// <summary>
        /// capture の直後・基準を差し替える直前に呼ぶ。今ドキュメントに居ない派生個体に「値が今の基準と対応していない」
        /// 印を付け、戻ってきて capture 済みの個体からは外す(この後の再マージで値が新しい基準へ揃う)。
        /// </summary>
        private void RememberDetached(EntityDocument document, DocumentState state, ulong instanceId)
        {
            if (!state.Baselines.TryGetValue(instanceId, out BaselineSnapshot? current))
            {
                return;
            }
            var liveEntities = new Dictionary<TargetRef, Entity>();
            CollectLive(document, instanceId, liveEntities, new(), new());

            state.Detached.TryGetValue(instanceId, out HashSet<TargetRef>? detached);
            detached?.RemoveWhere(liveEntities.ContainsKey);
            foreach (TargetRef target in current.Entities.Keys.Where(t => !liveEntities.ContainsKey(t)))
            {
                detached ??= state.Detached[instanceId] = new HashSet<TargetRef>();
                detached.Add(target);
            }
            if (detached is { Count: 0 })
            {
                state.Detached.Remove(instanceId);
            }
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
                // フォルダ(テンプレートの更新 / 上書きの結果)。親を付け替えるとフォルダは外れる(ReparentEntity)ので入れ直す。
                bool reparented = document.Index.ParentOf(live.Id) != parentId;
                if (reparented ? node.FolderPath.Length > 0 : !string.Equals(live.FolderPath, node.FolderPath, StringComparison.Ordinal))
                {
                    changes.Add(new SetEntityFolder(live.Id, node.FolderPath));
                }
                if (!live.ChildFolders.SequenceEqual(node.ChildFolders, StringComparer.Ordinal))
                {
                    foreach (string folder in live.ChildFolders.Except(node.ChildFolders, StringComparer.Ordinal).ToList())
                    {
                        changes.Add(new RemoveEntityFolder(live.Id, folder));
                    }
                    foreach (string folder in node.ChildFolders.Except(live.ChildFolders, StringComparer.Ordinal).ToList())
                    {
                        changes.Add(new AddEntityFolder(live.Id, folder));
                    }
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

        /// <summary>
        /// この個体がインスタンスのルート(= 配置そのもの)か。派生で、親が同じインスタンス由来でなければルート。
        /// ネストのルート(外側インスタンスの所有物として "5/1" のようなパスで指される個体)は、外側から見れば
        /// 外側インスタンスの内側なので false。
        /// </summary>
        public static bool IsInstanceRoot(EntityDocument document, Entity entity)
        {
            if (entity.DerivedFrom is not PrefabLink link)
            {
                return false;
            }
            EntityId parentId = document.Index.ParentOf(entity.Id);
            return !parentId.IsValid
                || !document.Index.TryGetEntity(parentId, out Entity parent)
                || parent.DerivedFrom is not PrefabLink parentLink
                || parentLink.InstanceId != link.InstanceId;
        }

        /// <summary>
        /// 配置を取り除く(= インスタンス丸ごと)。派生ツリーの削除 + 配置レコードの登録解除を **1 Undo** にする。
        /// <see cref="DeleteEntity"/> だけで消すとレコードが残り、保存時に「ルートを削除した上書き」として
        /// ブロブに焼き付く(消したはずのネストが参照として残る)。配置を消す操作は必ずこちらを通す。
        /// </summary>
        public bool RemoveInstance(EntityDocument document, ulong instanceId)
        {
            if (RemoveInstanceChanges(document, instanceId) is not { } changes)
            {
                return false;
            }
            document.ApplyLocalChanges(changes, "Remove Prefab Instance");
            return true;
        }

        /// <summary>配置を取り除く変更列(<see cref="RemoveInstance"/> の中身。未登録なら null)。</summary>
        private IReadOnlyList<ISceneChange>? RemoveInstanceChanges(EntityDocument document, ulong instanceId)
        {
            DocumentState state = State(document);
            PrefabInstanceRecord? record = state.Instances.FirstOrDefault(i => i.InstanceId == instanceId);
            if (record == null)
            {
                return null;
            }
            var changes = new List<ISceneChange>();
            foreach (Entity root in document.Index.Entities
                         .Where(e => e.DerivedFrom is PrefabLink l && l.InstanceId == instanceId && IsInstanceRoot(document, e))
                         .ToList())
            {
                changes.Add(new DeleteEntity(root.Id));
            }
            changes.Add(new UnregisterInstanceChange(this, document, record));
            return changes;
        }

        /// <summary>
        /// 削除の意味(<see cref="IEntityDocumentExtension.DeleteChanges"/>): 配置のルートなら配置ごと取り除く。
        /// ネストの中の個体(外側インスタンスの所有物)や派生でない個体には関与しない = 通常の DeleteEntity
        /// (レベルでは「テンプレートから消した」構造の上書きとして保存される)。
        /// </summary>
        public IReadOnlyList<ISceneChange>? DeleteChanges(EntityDocument document, Entity entity) =>
            entity.DerivedFrom is PrefabLink link && IsInstanceRoot(document, entity)
                ? RemoveInstanceChanges(document, link.InstanceId)
                : null;

        /// <summary>一時ドキュメント(クリップボード)を使い終えた: 状態と履歴の購読を捨てる。</summary>
        public void Release(EntityDocument document)
        {
            _states.Remove(document);
            // 履歴は共有され得る(本体の履歴)。同じ履歴を使うドキュメントが残っていれば購読の記録は残す(消すと二重に購読する)。
            if (!_states.Keys.Any(other => ReferenceEquals(other.Undo, document.Undo)))
            {
                _observedHistories.Remove(document.Undo);
            }
        }

        /// <summary>
        /// 複製 / コピー&ペーストの意味(<see cref="IEntityDocumentExtension.CopyInto"/>): 配置のルートなら、配置の記録を**現状から取り直して**
        /// 新しい InstanceId で写し、実体化する(<c>Docs/Design/EntityReference.md</c> §4「配置済み Prefab インスタンスの複製」)。
        /// <list type="bullet">
        /// <item>上書き・構造の追加/削除は原本の今の状態のまま(保存前の編集も含む)。上書きの記録も写す</item>
        /// <item>インスタンス側で追加した個体の永続 id は振り直す(原本と衝突させない)</item>
        /// <item>配置の中の個体の下に**別の配置**を置いていれば、それも一緒に(新しいインスタンスとして)複製する</item>
        /// <item>フォルダは原本と同じ</item>
        /// <item>オブジェクト参照の付け替えは呼び出し側(<see cref="EntityDuplication"/>)が <see cref="DuplicatedSubtree.Pairs"/> で行う</item>
        /// </list>
        /// ネストの中の個体(外側インスタンスの所有物)や派生でない個体には関与しない(null)。
        /// </summary>
        public DuplicatedSubtree? CopyInto(EntityDocument source, Entity entity, EntityDocument document, EntityId parent, int index)
        {
            if (entity.DerivedFrom is not PrefabLink link || !IsInstanceRoot(source, entity)
                || !_states.TryGetValue(source, out DocumentState? sourceState))
            {
                return null;
            }
            PrefabInstanceRecord? original = sourceState.Instances.FirstOrDefault(i => i.InstanceId == link.InstanceId);
            if (original == null)
            {
                return null;
            }
            DocumentState state = State(document);

            // 記録を現状から取り直し、ブロブと同じ直列化で深く写す(持ち越しの記録を原本と共有しない)。
            // InstanceId と追加個体の id は**写し先の**採番から振る(写し先の番号と衝突させない)。
            var carrier = new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion };
            carrier.Instances.Add(CaptureInstance(source, original));
            PrefabInstanceRecord copy = Decode(new FieldTaggedSerializer().SerializeRuntime(carrier)).Instances.Single();
            copy.InstanceId = NextInstanceId(state);
            copy.Index = index;
            var renumbered = new Renumbering();
            RenumberAdded(document, copy, renumbered);

            PrefabMergeResult result = Merge(document, copy, state);
            if (result.Roots.Count == 0)
            {
                return null; // 読み込めない / 循環 —— 何も置かない
            }
            SeedOverrides(state, copy); // 上書きの記録 = 原本の記録(値がテンプレートと同じでも上書きのまま)

            var pairs = new List<(Entity Source, Entity Clone)>();
            var componentPairs = new List<(ComponentInstance Source, ComponentInstance Clone)>();
            Entity root = result.Roots[0];
            PairSubtrees(link.InstanceId, entity, root, renumbered, pairs, componentPairs);

            var changes = new List<ISceneChange> { new RegisterInstanceChange(this, document, copy) };
            for (int k = 0; k < result.Roots.Count; k++)
            {
                result.Roots[k].FolderPath = entity.FolderPath;
                EntityDuplication.Flatten(result.Roots[k], parent, index + k, changes); // 複数ルートは並びどおり
            }

            // 付け替えを掛ける値 = 原本から来た値だけ: 上書きされたパス(値は原本のドキュメントの identity で書かれている)と、
            // インスタンス側で追加した個体(コンポーネント丸ごと)。テンプレート由来の値は実体化で写し先の番号になっている。
            var overridePaths = new Dictionary<TargetRef, List<string>>();
            foreach (PropertyOverrideRecord over in copy.Properties)
            {
                if (!overridePaths.TryGetValue(over.Target, out List<string>? paths))
                {
                    overridePaths[over.Target] = paths = new List<string>();
                }
                paths.Add(over.Field);
            }
            // 1 つの値は 1 回だけ変換する: 祖先のパス(配列全体など)も上書きされていれば、子のパス(要素)は祖先の変換に含まれる。
            // 両方を変換すると、1 回目で写し先の identity になった値を 2 回目に原本の表で引き直し、集合の外と取り違える。
            foreach (List<string> paths in overridePaths.Values)
            {
                List<string> outermost = paths.Distinct(StringComparer.Ordinal)
                    .Where(path => !paths.Any(other => !string.Equals(other, path, StringComparison.Ordinal)
                        && FieldPath.IsSameOrInside(path, other)))
                    .ToList();
                paths.Clear();
                paths.AddRange(outermost);
            }
            var ownClones = pairs.Select(p => p.Clone).ToList();
            var rewriters = new List<Action<Func<SceneObjectRef, SceneObjectRef>>>
            {
                map =>
                {
                    Func<ZnTypeRef, PropertyValue, PropertyValue> transform =
                        (type, value) => SceneObjectRefs.Map(type, value, _entities.Registry, map);
                    foreach (Entity clone in ownClones)
                    {
                        foreach (ComponentInstance component in clone.Components)
                        {
                            if (component.DerivedFrom is not PrefabLink componentLink)
                            {
                                SceneObjectRefs.Rewrite(component.Type, component.Values, _entities.Registry, map); // 追加コンポーネント
                            }
                            else if (overridePaths.TryGetValue(componentLink.Target, out List<string>? paths))
                            {
                                foreach (string path in paths)
                                {
                                    FieldPath.TryTransform(_entities.Registry, component.Type, component.Values, path, transform);
                                }
                            }
                        }
                    }
                },
            };

            // 配置の中の個体の下に置かれた**別の配置**(独立したインスタンス。この記録には入っていない)も、複製側の対応する
            // 個体の下の同じ位置へ複製する(原本の並び順の昇順に挿す = 並びが保たれる)。
            foreach ((Entity from, Entity to) in pairs.ToList())
            {
                for (int i = 0; i < from.Children.Count; i++)
                {
                    Entity child = from.Children[i];
                    if (child.DerivedFrom is PrefabLink childLink && childLink.InstanceId != link.InstanceId
                        && CopyInto(source, child, document, to.Id, i) is { } nested)
                    {
                        changes.AddRange(nested.Changes);
                        pairs.AddRange(nested.Pairs);
                        componentPairs.AddRange(nested.ComponentPairs);
                        rewriters.Add(nested.RewriteReferences);
                    }
                }
            }
            return new DuplicatedSubtree(changes, root, pairs, componentPairs, map =>
            {
                foreach (Action<Func<SceneObjectRef, SceneObjectRef>> rewrite in rewriters)
                {
                    rewrite(map);
                }
            });
        }

        /// <summary>追加個体の id の振り直し表(原本の id → 複製の id)。</summary>
        private sealed class Renumbering
        {
            public Dictionary<ulong, ulong> Entities { get; } = new();
            public Dictionary<ulong, ulong> Components { get; } = new();
        }

        /// <summary>インスタンス側で追加した個体(ブロブの中にだけ居る永続 id)の id を新しく採番し直す。</summary>
        private static void RenumberAdded(EntityDocument document, PrefabInstanceRecord record, Renumbering renumbered)
        {
            ulong NewComponentId(ulong old)
            {
                ulong id = document.AllocateComponentId().Value;
                renumbered.Components[old] = id;
                return id;
            }
            void Visit(EntityRecord entity)
            {
                ulong id = document.AllocateEntityId().Value;
                renumbered.Entities[entity.Id] = id;
                entity.Id = id;
                foreach (ComponentRecord component in entity.Components)
                {
                    component.Id = NewComponentId(component.Id);
                }
                foreach (EntityRecord child in entity.Children)
                {
                    Visit(child);
                }
            }
            foreach (AddedEntityRecord added in record.AddedEntities)
            {
                Visit(added.Entity);
            }
            foreach (AddedComponentRecord added in record.AddedComponents)
            {
                added.Component.Id = NewComponentId(added.Component.Id);
            }
        }

        /// <summary>
        /// 原本の部分木と複製の部分木を個体ごとに対にする(並び順は使わない = 伝播で原本の並びが変わっていても取り違えない)。
        /// <list type="bullet">
        /// <item>派生個体(Entity / コンポーネント)= テンプレート上の宛先(<see cref="PrefabLink.Target"/>)</item>
        /// <item>インスタンス側で追加した個体 = 振り直し表(原本の id → 複製の id)</item>
        /// </list>
        /// 別の配置(<paramref name="instanceId"/> 以外のインスタンス)は対象外(呼び出し側が別に複製する)。
        /// </summary>
        private static void PairSubtrees(
            ulong instanceId, Entity source, Entity clone, Renumbering renumbered,
            List<(Entity Source, Entity Clone)> pairs, List<(ComponentInstance Source, ComponentInstance Clone)> componentPairs)
        {
            pairs.Add((source, clone));
            foreach (ComponentInstance component in source.Components)
            {
                ComponentInstance? match = null;
                if (component.DerivedFrom is PrefabLink componentLink)
                {
                    if (componentLink.InstanceId == instanceId)
                    {
                        match = clone.Components.FirstOrDefault(
                            c => c.DerivedFrom is PrefabLink l && l.Target.Equals(componentLink.Target));
                    }
                }
                else if (renumbered.Components.TryGetValue(component.Id.Value, out ulong newId))
                {
                    match = clone.Components.FirstOrDefault(c => c.DerivedFrom == null && c.Id.Value == newId);
                }
                if (match != null)
                {
                    componentPairs.Add((component, match));
                }
            }
            foreach (Entity child in source.Children)
            {
                Entity? match = null;
                if (child.DerivedFrom is PrefabLink childLink)
                {
                    if (childLink.InstanceId == instanceId)
                    {
                        match = clone.Children.FirstOrDefault(
                            c => c.DerivedFrom is PrefabLink l && l.Target.Equals(childLink.Target));
                    }
                }
                else if (renumbered.Entities.TryGetValue(child.Id.Value, out ulong newId))
                {
                    match = clone.Children.FirstOrDefault(c => c.DerivedFrom == null && c.Id.Value == newId);
                }
                if (match != null)
                {
                    PairSubtrees(instanceId, child, match, renumbered, pairs, componentPairs);
                }
            }
        }

        // 現存する最大ではなく**採番上限**から振る(同一セッション内でも、消したインスタンスの番号を再利用しない)。
        private static ulong NextInstanceId(DocumentState state)
        {
            ulong existing = state.Instances.Count == 0 ? 0 : state.Instances.Max(i => i.InstanceId);
            state.InstanceIdHighWater = Math.Max(state.InstanceIdHighWater, existing) + 1;
            return state.InstanceIdHighWater;
        }

        /// <summary>
        /// ブロブの中にだけ居る永続 id(インスタンス側で追加したエンティティ / コンポーネント)を、ドキュメントの採番へ
        /// 申告する。これらは永続ツリーの走査では見えないので、申告しないと同じ番号が新しい個体へ振られ得る。
        /// </summary>
        private static void ReserveBlobIds(EntityDocument document, IEnumerable<PrefabInstanceRecord> instances)
        {
            ulong maxEntity = 0;
            ulong maxComponent = 0;
            void Visit(EntityRecord record)
            {
                maxEntity = Math.Max(maxEntity, record.Id);
                foreach (ComponentRecord component in record.Components)
                {
                    maxComponent = Math.Max(maxComponent, component.Id);
                }
                foreach (EntityRecord child in record.Children)
                {
                    Visit(child);
                }
            }
            foreach (PrefabInstanceRecord instance in instances)
            {
                foreach (AddedEntityRecord added in instance.AddedEntities)
                {
                    Visit(added.Entity);
                }
                foreach (AddedComponentRecord added in instance.AddedComponents)
                {
                    maxComponent = Math.Max(maxComponent, added.Component.Id);
                }
            }
            document.ReserveIds(maxEntity, maxComponent);
        }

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

        /// <summary><see cref="RegisterInstanceChange"/> の逆(配置の取り除き)。Undo で同じレコードが戻る。</summary>
        private sealed class UnregisterInstanceChange : ISceneChange
        {
            private readonly PrefabLevelExtension _extension;
            private readonly EntityDocument _document;
            private readonly PrefabInstanceRecord _record;

            public UnregisterInstanceChange(
                PrefabLevelExtension extension, EntityDocument document, PrefabInstanceRecord record)
            {
                _extension = extension;
                _document = document;
                _record = record;
            }

            public string Label => "Remove Prefab Instance";

            public SceneChangeKind Kind => SceneChangeKind.ComponentChanged;

            public EntityId Entity => EntityId.None;

            public void Apply(EntityDocument doc) => _extension.State(_document).Instances.Remove(_record);

            public void Invert(EntityDocument doc) => _extension.State(_document).Instances.Add(_record);
        }
    }
}
