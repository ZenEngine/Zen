using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 開いている 1 ドキュメント(レベル / Prefab)の編集セッション。authoritative な編集モデル
    /// (<see cref="EntityAsset"/>)+ O(1) 索引(<see cref="LevelIndex"/>)+ 変更世代(<see cref="Revision"/>)
    /// を束ね、<b>唯一の編集入口</b> <see cref="ApplyLocalChange"/> を提供する。全編集はここを通り、Undo 記録・
    /// 索引維持・<see cref="Changed"/> 通知を一括で行う。
    ///
    /// EntityId/ComponentId の採番権はこの document。Editor 採番は 1 から単調増加(Runtime レンジ未満)。
    ///
    /// <para>
    /// **拡張(<see cref="IEntityDocumentExtension"/>)の呼び出し順**が肝:
    /// 読込 = ID seed(永続のみ)→ 拡張の Hydrate(派生を実体化・seed 済み allocator から採番)→ 索引再構築。
    /// 保存 = <see cref="IAssetSession.PrepareForSave"/> → 拡張の Capture(派生から自分のブロブを作り直す)
    /// → 直列化(<see cref="LevelPersistence.Capture"/> が派生を除外)。
    /// </para>
    /// </summary>
    public sealed class EntityDocument
    {
        private readonly IUndoRedo _undo;
        // 編集セッション(id + asset + 未保存状態)は汎用の AssetSession を合成して持つ。
        // EntityDocument はその上にツリー編集(索引・変更コマンド)を足す。
        private readonly AssetSession<EntityAsset> _session;
        private readonly IReadOnlyList<IEntityDocumentExtension> _extensions;
        private ulong _nextEntityId;
        private ulong _nextComponentId;
        // 派生個体(保存されない)のセッション id。永続の採番とは別の番号空間(保存する採番上限を押し上げない)。
        private ulong _nextDerivedEntityId = EntityId.DerivedRangeStart;
        private ulong _nextDerivedComponentId = ComponentId.DerivedRangeStart;

        public LevelIndex Index { get; } = new();

        /// <summary>このドキュメントの編集が積まれる Undo 履歴(詳細パネルが「どのドキュメントのプロパティか」を引く鍵にもなる)。</summary>
        public IUndoRedo Undo => _undo;

        private EntityDocumentValueOwner? _valueOwner;

        /// <summary>
        /// 詳細パネルのスロットの持ち主(<see cref="ComponentPropertyTarget"/>)。値の書き込みを <see cref="ApplyLocalChanges"/> で確定する
        /// (Docs/Design/SceneEditModel.md §3.2)。
        /// </summary>
        public Reflection.IValueSlotOwner ValueOwner => _valueOwner ??= new EntityDocumentValueOwner(this);

        /// <summary>この document の編集セッション(保存はこれを <see cref="IAssetManager.SaveAsync"/> へ渡す)。</summary>
        public IAssetSession Session => _session;

        public EntityAsset Asset => _session.Asset;
        public AssetId AssetId => _session.AssetId;

        /// <summary>このドキュメント(開いている間)を表す値。未保存のドキュメント(アセット id なし)どうしを区別する(クリップボードの「同じドキュメントか」)。</summary>
        public Guid SessionKey { get; } = Guid.NewGuid();

        /// <summary>変更世代(編集のたびに +1)。</summary>
        public uint Revision { get; private set; }

        /// <summary>未保存編集があるか(このセッションが dirty の真実)。保存で解除。</summary>
        public bool IsDirty => _session.IsDirty;

        /// <summary>編集が適用されたとき(Outliner 等が該当だけ更新するために購読)。</summary>
        public event Action<SceneChangeBatch>? Changed;

        /// <summary>dirty 状態が変化したとき(SceneService が AssetManager へ橋渡しする)。</summary>
        public event Action<bool>? DirtyChanged
        {
            add => _session.DirtyChanged += value;
            remove => _session.DirtyChanged -= value;
        }

        // 開いているドキュメントの弱参照表(新しい順に探す)。詳細パネルのプロパティ編集子は「どのドキュメントの値か」を
        // 直接は知らないので、編集に使う Undo 履歴から引く(レベル = アプリ共有の履歴 / Prefab エディタ = 窓ごとの履歴)。
        // 同じ履歴で作り直された古いドキュメント(レベルの切り替え)より、新しい方が勝つ。UI スレッド専用。
        private static readonly List<WeakReference<EntityDocument>> s_documents = new();

        private static void Register(EntityDocument document)
        {
            s_documents.RemoveAll(reference => !reference.TryGetTarget(out _));
            s_documents.Add(new WeakReference<EntityDocument>(document));
        }

        /// <summary>
        /// この個体(参照同一)を索引に持つドキュメント(無ければ null)。行のダブルクリック等、「エンティティだけが
        /// 渡ってきて、どの窓(レベル/Prefab エディタ)のものか分からない」受け手が引く。新しい順。
        /// </summary>
        public static EntityDocument? FindOwning(Entity entity)
        {
            for (int i = s_documents.Count - 1; i >= 0; i--)
            {
                if (s_documents[i].TryGetTarget(out EntityDocument? document)
                    && document.Index.TryGetEntity(entity.Id, out Entity indexed)
                    && ReferenceEquals(indexed, entity))
                {
                    return document;
                }
            }
            return null;
        }

        /// <summary>この Undo 履歴へ編集を積む、いちばん新しいドキュメント(無ければ null)。</summary>
        public static EntityDocument? FindForUndo(IUndoRedo? undo)
        {
            if (undo == null)
            {
                return null;
            }
            for (int i = s_documents.Count - 1; i >= 0; i--)
            {
                if (s_documents[i].TryGetTarget(out EntityDocument? document) && ReferenceEquals(document._undo, undo))
                {
                    return document;
                }
            }
            return null;
        }

        public EntityDocument(EntityAsset asset, IUndoRedo undo,
            IEnumerable<IEntityDocumentExtension>? extensions = null)
        {
            if (asset == null)
            {
                throw new ArgumentNullException(nameof(asset));
            }
            _undo = undo ?? throw new ArgumentNullException(nameof(undo));
            Register(this);
            // id の正本は EntityAsset 自身(ロード時に AssetManager が設定)。セッションはそれを導出する。
            _session = new AssetSession<EntityAsset>(asset);
            _extensions = extensions?.ToArray() ?? Array.Empty<IEntityDocumentExtension>();

            // ⓪ 前回のドキュメントが残した派生個体を取り除く。アセットはキャッシュされ得るので、同じ EntityAsset に対して
            //    ドキュメントを作り直す(シーンを開き直す)と、木には前回の拡張が実体化した派生個体が残っている。残したまま
            //    ② へ進むと二重に実体化され、同じ親の下に同じ EntityId の個体が 2 つできる(派生個体の id はドキュメントごとに
            //    同じ番号から振る)。派生個体は保存対象ではなく拡張が毎回作り直すものなので、ここで捨ててよい。
            StripDerived(asset.Entities);
            // ① ID seed は**永続ツリーだけ**を見て行う(この時点で派生は存在しない)。拡張が派生を作る前に
            //    allocator を永続 ID の上へ押し上げておかないと、派生 ID が永続 ID と衝突する。
            SeedIdsAndAllocators(asset);
            // ② 拡張が自分のブロブから派生エンティティを実体化する(採番は seed 済みの allocator から)。
            HydrateExtensions();
            // ③ 索引は派生も含めて最後に作る(派生が索引に無いと選択もピッキングも壊れる)。
            Index.Rebuild(asset);

            // 保存の直前に拡張へブロブを作らせる(この後の直列化が派生を除外するので、ここが唯一の退避点)。
            _session.PrepareForSaveHook = CaptureExtensions;
        }

        private static void StripDerived(IList<Entity> entities)
        {
            for (int i = entities.Count - 1; i >= 0; i--)
            {
                Entity entity = entities[i];
                if (entity.DerivedFrom != null)
                {
                    entities.RemoveAt(i); // 部分木ごと(派生の下にぶら下がる追加個体も、拡張がブロブから作り直す)
                    continue;
                }
                for (int c = entity.Components.Count - 1; c >= 0; c--)
                {
                    if (entity.Components[c].DerivedFrom != null)
                    {
                        entity.RemoveComponent(entity.Components[c]);
                    }
                }
                StripDerived(entity.Children);
            }
        }

        /// <summary>
        /// この個体を削除する変更列。拡張が意味を持つ個体(Prefab の配置ルート等)はその拡張が決め、それ以外は
        /// 通常の <see cref="DeleteEntity"/>。削除の入口は必ずここを通す(<see cref="IEntityDocumentExtension.DeleteChanges"/>)。
        /// </summary>
        public IReadOnlyList<ISceneChange> DeleteChangesFor(Entity entity)
        {
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                if (extension.DeleteChanges(this, entity) is { } changes)
                {
                    return changes;
                }
            }
            return new ISceneChange[] { new DeleteEntity(entity.Id) };
        }

        /// <summary>
        /// 拡張が持つ個体(Prefab の配置ルート等)を <paramref name="source"/> からこのドキュメントへ写す
        /// (<see cref="IEntityDocumentExtension.CopyInto"/>。source = this なら複製)。どの拡張も関与しなければ null。
        /// 変更列は適用しない(<see cref="EntityDuplication"/> がまとめて適用する)。
        /// </summary>
        public DuplicatedSubtree? CopyFrom(EntityDocument source, Entity entity, EntityId parent, int index)
        {
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                if (extension.CopyInto(source, entity, this, parent, index) is { } copied)
                {
                    return copied;
                }
            }
            return null;
        }

        /// <summary>このドキュメントに載っている拡張(一時ドキュメントを同じ拡張で作るため)。</summary>
        public IReadOnlyList<IEntityDocumentExtension> Extensions => _extensions;

        /// <summary>一時ドキュメントを使い終えた(拡張が抱えた状態を捨てる)。開いているドキュメントには呼ばない。</summary>
        public void ReleaseExtensions()
        {
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                extension.Release(this);
            }
        }

        /// <summary>
        /// 開かずに捨てる(組んだが有効化しなかった文書 = <see cref="Services.ISceneService.PrepareSceneAsync"/> の後で切り替えを取りやめた)。
        /// <see cref="FindOwning"/> / <see cref="FindForUndo"/> の対象から外し、拡張が抱えた状態を捨てる。有効化した文書には呼ばない。
        /// </summary>
        public void Discard()
        {
            s_documents.RemoveAll(reference => !reference.TryGetTarget(out EntityDocument? document) || ReferenceEquals(document, this));
            ReleaseExtensions();
        }

        private void HydrateExtensions()
        {
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                byte[]? data = Asset.Extensions
                    .FirstOrDefault(e => string.Equals(e.Kind, extension.Kind, StringComparison.Ordinal))?.Data;
                using System.Diagnostics.Activity? activity =
                    Diagnostics.EditorTelemetry.Level.StartActivity(Diagnostics.EditorTelemetry.Spans.LevelExtension);
                activity?.SetTag("extension", extension.Kind);
                extension.Hydrate(this, data);
            }
        }

        private void CaptureExtensions()
        {
            // 採番上限を保存内容へ書く(保存の直前 = 唯一の退避点)。削除済みの番号を再利用しないため。
            Asset.EntityIdHighWater = Math.Max(Asset.EntityIdHighWater, _nextEntityId);
            Asset.ComponentIdHighWater = Math.Max(Asset.ComponentIdHighWater, _nextComponentId);
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                byte[]? data = extension.Capture(this);
                Asset.Extensions.RemoveAll(e => string.Equals(e.Kind, extension.Kind, StringComparison.Ordinal));
                if (data is { Length: > 0 })
                {
                    Asset.Extensions.Add(new DocumentExtensionRecord { Kind = extension.Kind, Data = data });
                }
            }
        }

        // 採番カウンタを「保存された採番上限」と「現存する最大 id」の大きい方へ(= 削除済みの番号を再利用しない)。
        // 旧データ(上限 0)は現存する id から再開する。ID 未割当のもの(モック等)へはここで採番する。
        private void SeedIdsAndAllocators(EntityAsset world)
        {
            _nextEntityId = world.EntityIdHighWater;
            _nextComponentId = world.ComponentIdHighWater;
            foreach (Entity root in world.Entities)
            {
                ScanMax(root);
            }
            foreach (Entity root in world.Entities)
            {
                AssignMissing(root);
            }
        }

        private void ScanMax(Entity entity)
        {
            if (entity.Id.IsValid && !entity.Id.IsRuntimeSpawned && !entity.Id.IsDerivedSession)
            {
                _nextEntityId = Math.Max(_nextEntityId, entity.Id.Value);
            }
            foreach (ComponentInstance c in entity.Components)
            {
                if (c.Id.IsValid && !c.Id.IsRuntimeSpawned && !c.Id.IsDerivedSession)
                {
                    _nextComponentId = Math.Max(_nextComponentId, c.Id.Value);
                }
            }
            foreach (Entity child in entity.Children)
            {
                ScanMax(child);
            }
        }

        private void AssignMissing(Entity entity)
        {
            if (!entity.Id.IsValid)
            {
                entity.Id = AllocateEntityId();
            }
            foreach (ComponentInstance c in entity.Components)
            {
                if (!c.Id.IsValid)
                {
                    c.Id = AllocateComponentId();
                }
            }
            foreach (Entity child in entity.Children)
            {
                AssignMissing(child);
            }
        }

        /// <summary>新しい Editor 採番の EntityId(世界内一意・単調増加)。</summary>
        public EntityId AllocateEntityId() => new(++_nextEntityId);

        /// <summary>新しい Editor 採番の ComponentId(世界内一意・単調増加)。</summary>
        public ComponentId AllocateComponentId() => new(++_nextComponentId);

        /// <summary>
        /// 派生個体(拡張がテンプレートから実体化する、保存されない個体)のセッション id。永続の採番とは別の番号空間で、
        /// 保存される採番上限に影響しない。セッションを跨いで安定しない(同一性は拡張の側のキーで持つ)。
        /// </summary>
        public EntityId AllocateDerivedEntityId() => new(++_nextDerivedEntityId);

        /// <summary><see cref="AllocateDerivedEntityId"/> のコンポーネント版。</summary>
        public ComponentId AllocateDerivedComponentId() => new(++_nextDerivedComponentId);

        /// <summary>
        /// 既に使われている永続 id を採番済みとして申告する(拡張のブロブの中にだけ居る個体 = インスタンス側で追加した
        /// エンティティ / コンポーネント。永続ツリーの走査では見えない)。以後の採番はこれより上になる。
        /// </summary>
        public void ReserveIds(ulong maxEntityId, ulong maxComponentId)
        {
            if ((maxEntityId & (EntityId.RuntimeRangeStart | EntityId.DerivedRangeStart)) == 0)
            {
                _nextEntityId = Math.Max(_nextEntityId, maxEntityId);
            }
            if ((maxComponentId & (ComponentId.RuntimeRangeStart | ComponentId.DerivedRangeStart)) == 0)
            {
                _nextComponentId = Math.Max(_nextComponentId, maxComponentId);
            }
        }

        // ===== 唯一の編集入口 =====

        /// <summary>ローカル編集を適用する。Undo 記録 + 索引維持 + Changed 通知を行う。</summary>
        public void ApplyLocalChange(ISceneChange change)
        {
            if (change == null)
            {
                throw new ArgumentNullException(nameof(change));
            }

            // 旧 callback からの復元は二重記録しない。
            if (_undo.IsRestoring)
            {
                change.Apply(this);
                RaiseChanged(change);
                return;
            }

            _undo.Execute(new SceneUndoChange(this, Array.AsReadOnly(new[] { change }), change.Label));
        }

        /// <summary>
        /// 複数の変更を **1 バッチ・1 Undo エントリ**として適用する(Prefab の配置のように、
        /// 「1 操作 = N 個の変更」になるもの)。Undo は逆順に Invert する。
        /// 購読側(Outliner / SceneSync)はバッチを受け取れるので無改造で追従する。
        /// </summary>
        public void ApplyLocalChanges(IReadOnlyList<ISceneChange> changes, string? label = null)
        {
            if (changes == null)
            {
                throw new ArgumentNullException(nameof(changes));
            }
            if (changes.Count == 0)
            {
                return;
            }

            void ApplyAll()
            {
                foreach (ISceneChange change in changes)
                {
                    change.Apply(this);
                }
            }

            if (_undo.IsRestoring)
            {
                ApplyAll();
                RaiseChanged(changes);
                return;
            }

            // 呼び出し元のリストの再利用で履歴が書き換わらないよう固定する。
            _undo.Execute(new SceneUndoChange(this, Array.AsReadOnly(changes.ToArray()), label ?? changes[0].Label));
        }

        /// <summary>
        /// 詳細パネルの値の確定(<see cref="EntityDocumentValueOwner"/>)。<see cref="ApplyLocalChanges"/> と同じ 1 経路で、加えて
        /// 編集したハンドルの観測者(<paramref name="notify"/>)を同じ記録に添える。値だけの記録は、まとめるトランザクション(ライブ編集)の中で
        /// 同じコンポーネントへの続いた確定と 1 つにまとまる(Docs/Design/SceneEditModel.md §3.2)。
        /// </summary>
        internal void ApplyValueChanges(IReadOnlyList<SetComponentValuesChange> changes, string label, Action<UndoOrigin>? notify)
        {
            if (changes.Count == 0)
            {
                return;
            }
            if (_undo.IsRestoring)
            {
                foreach (SetComponentValuesChange change in changes)
                {
                    change.Apply(this);
                }
                RaiseChanged(changes.ToArray());
                return;
            }
            _undo.Execute(new SceneUndoChange(this, Array.AsReadOnly<ISceneChange>(changes.ToArray()), label, notify));
        }

        // モデルへの適用と通知を分離する。通知は履歴の記録/カーソルの更新後に呼ばれるので、
        // Outliner や SceneSync の例外を「モデルの復元失敗」として扱わない。
        private sealed class SceneUndoChange(
            EntityDocument document, IReadOnlyList<ISceneChange> changes, string label, Action<UndoOrigin>? notify = null)
            : IUndoChange, IUndoChangeNotification, IMergeableUndoChange, IUndoChangeState
        {
            public string Label => label;
            public bool AffectsContent => true;

            /// <summary>値だけの記録が A → B → A と戻った(まとめた結果が何も変えない)なら空 = 履歴から消える。</summary>
            public bool IsEmpty => changes.All(change => change is SetComponentValuesChange { IsNoOp: true });

            /// <summary>
            /// 値だけの記録どうし(同じ文書・同じ観測者・同じコンポーネントの並びで、前の新値 = 後の旧値)を 1 つにまとめる。
            /// 構造の変更を含む記録・別の観測者の記録はまとめない(まとめると Undo の単位や通知先が変わる)。
            /// </summary>
            public bool TryMerge(IUndoChange newer, out IUndoChange merged)
            {
                merged = this;
                if (newer is not SceneUndoChange next || !ReferenceEquals(next.Document, document)
                    || !Equals(next.Notify, notify) || next.Changes.Count != changes.Count)
                {
                    return false;
                }
                var combined = new ISceneChange[changes.Count];
                for (int i = 0; i < changes.Count; i++)
                {
                    if (changes[i] is not SetComponentValuesChange earlier || next.Changes[i] is not SetComponentValuesChange later
                        || earlier.MergeWith(later) is not { } joined)
                    {
                        return false;
                    }
                    combined[i] = joined;
                }
                merged = new SceneUndoChange(document, Array.AsReadOnly(combined), label, notify);
                return true;
            }

            private EntityDocument Document => document;
            private IReadOnlyList<ISceneChange> Changes => changes;
            private Action<UndoOrigin>? Notify => notify;

            public void Redo()
            {
                foreach (ISceneChange change in changes)
                {
                    change.Apply(document);
                }
            }

            public void Undo()
            {
                for (int i = changes.Count - 1; i >= 0; i--)
                {
                    changes[i].Invert(document);
                }
            }

            public void NotifyApplied(UndoOrigin origin)
            {
                // AssetSession の既存 dirty 契約は保守的なフラグ。保存後の Undo/Redo でも立てる。
                // 共有履歴全体の IsDirty を使うと、別アセットの編集までこの document に混ざる。
                List<Exception>? failures = null;
                try { document._session.MarkDirty(); }
                catch (Exception exception) { (failures ??= new()).Add(exception); }
                try { document.RaiseChanged(changes, origin is UndoOrigin.Undo or UndoOrigin.Rollback, fromHistory: origin != UndoOrigin.Edit); }
                catch (Exception exception) { (failures ??= new()).Add(exception); }
                try { notify?.Invoke(origin); }
                catch (Exception exception) { (failures ??= new()).Add(exception); }
                if (failures != null)
                {
                    throw new AggregateException("Scene change observers failed.", failures);
                }
            }
        }

        /// <summary>
        /// 未保存にする。編集(<see cref="ApplyLocalChange"/>)は自動で立つので、文書の内容を変えずに未保存にしたいとき
        /// (拡張のブロブだけが変わった等)に呼ぶ。値の編集は詳細パネルも含めて <see cref="ApplyLocalChanges"/> を通す
        /// (Docs/Design/SceneEditModel.md)。
        /// </summary>
        public void MarkDirty() => _session.MarkDirty();

        /// <summary>保存後など、未保存状態を解除する。</summary>
        public void ClearDirty() => _session.MarkSaved();

        /// <summary>Runtime 起点の変更を適用する(Undo に積まない/送り返さない。Phase 3 で stamp/suppress を足す)。</summary>
        public void ApplyRemoteChange(ISceneChange change)
        {
            if (change == null)
            {
                throw new ArgumentNullException(nameof(change));
            }
            change.Apply(this);
            RaiseChanged(change, fromRemote: true); // remote(ランタイム)起点 → SceneSync は送り返さない
        }

        /// <summary>
        /// **派生変更**を適用する(テンプレート更新の伝播など、拡張が導出した変更)。
        ///
        /// <list type="bullet">
        /// <item><b>Undo に積まない</b>: ユーザーの操作ではない</item>
        /// <item><b>dirty にしない</b>: 派生ツリーは保存対象ではないので、ドキュメントの保存内容は変わっていない</item>
        /// <item><b>Changed は出す</b>: Outliner も SceneSync も既存経路のまま追従する(ランタイムへも飛ぶ)</item>
        /// </list>
        ///
        /// <b>1 回の伝播 = 1 バッチ・<see cref="Revision"/> は +1 のみ</b>。呼び出し側は順序を固定して渡すこと
        /// (削除 → 生成 → reparent/rename → 値変更)。
        /// </summary>
        public void ApplyDerivedChanges(IReadOnlyList<ISceneChange> changes)
        {
            if (changes == null)
            {
                throw new ArgumentNullException(nameof(changes));
            }
            if (changes.Count == 0)
            {
                return;
            }
            foreach (ISceneChange change in changes)
            {
                change.Apply(this);
            }
            PublishDerivedChanges(changes);
        }

        /// <summary>
        /// 既にモデルへ書いた**派生変更**を観測者へ通知する(<see cref="ApplyDerivedChanges"/> の通知の半分)。
        /// Undo の再生の本体で値を書き、通知は再生後(<c>IUndoChangeNotification</c>)へ分ける拡張が使う
        /// (観測者の例外を「モデルの復元失敗」として履歴を止めないため)。
        /// </summary>
        public void PublishDerivedChanges(IReadOnlyList<ISceneChange> appliedChanges)
        {
            ArgumentNullException.ThrowIfNull(appliedChanges);
            if (appliedChanges.Count == 0)
            {
                return;
            }
            Revision++;
            PublishChanged(new SceneChangeBatch(appliedChanges, Inverted: false, FromRemote: false, FromDerived: true));
        }

        private void RaiseChanged(ISceneChange change, bool inverted = false, bool fromRemote = false)
        {
            Revision++;
            PublishChanged(new SceneChangeBatch(new[] { change }, inverted, fromRemote));
        }

        private void RaiseChanged(IReadOnlyList<ISceneChange> changes, bool inverted = false, bool fromHistory = false)
        {
            Revision++;
            PublishChanged(new SceneChangeBatch(changes, inverted, FromHistory: fromHistory));
        }

        private void PublishChanged(SceneChangeBatch batch)
        {
            List<Exception>? failures = null;
            if (Changed != null)
            {
                foreach (Action<SceneChangeBatch> observer in Changed.GetInvocationList())
                {
                    try { observer(batch); }
                    catch (Exception exception) { (failures ??= new()).Add(exception); }
                }
            }
            if (failures != null)
            {
                throw new AggregateException("Scene change observers failed.", failures);
            }
        }

        // ===== 変更コマンドが使う構造プリミティブ(索引と LevelAsset を atomically に更新) =====

        internal Entity GetEntity(EntityId id) =>
            Index.TryGetEntity(id, out Entity entity)
                ? entity
                : throw new KeyNotFoundException($"Entity not in document: {id}");

        internal IList<Entity> SiblingList(EntityId parent) =>
            parent.IsValid ? GetEntity(parent).Children : Asset.Entities;

        /// <summary>親(ルートなら文書直下)の子の並びでの位置(文書に無い id は KeyNotFoundException)。</summary>
        public int IndexInParent(EntityId id)
        {
            EntityId parent = Index.ParentOf(id);
            return SiblingList(parent).IndexOf(GetEntity(id));
        }

        /// <summary>
        /// <paramref name="entities"/> のうち「選択済みの祖先を持たない」ものだけを、元の順序で返す。
        /// 部分木単位の操作(削除・複製)は親と子を両方選ばれても親 1 回で済む。子を別に扱うと、削除では親の
        /// Unlink 後に子が索引に無く <see cref="GetEntity"/> が投げ、複製では子が二重に写る。
        /// </summary>
        public List<Entity> TopMost(IReadOnlyList<Entity> entities)
        {
            var ids = new HashSet<EntityId>(entities.Select(e => e.Id));
            return entities.Where(e =>
            {
                for (EntityId parent = Index.ParentOf(e.Id); parent.IsValid; parent = Index.ParentOf(parent))
                {
                    if (ids.Contains(parent))
                    {
                        return false;
                    }
                }
                return true;
            }).ToList();
        }

        /// <summary>entity を parent の index 位置へ挿入し、子孫ごと索引へ登録する(Create/Delete-undo 用)。</summary>
        internal void LinkEntity(Entity entity, EntityId parent, int index)
        {
            IList<Entity> siblings = SiblingList(parent);
            siblings.Insert(Math.Clamp(index, 0, siblings.Count), entity);
            Index.AddSubtree(entity, parent);
        }

        /// <summary>entity を現在位置から外し、子孫ごと索引から外す(Delete/Create-undo 用)。</summary>
        internal void UnlinkEntity(Entity entity)
        {
            SiblingList(Index.ParentOf(entity.Id)).Remove(entity);
            Index.RemoveSubtree(entity);
        }

        /// <summary>entity を newParent の index 位置へ付け替える(子孫の登録は不変。親リンクのみ更新)。</summary>
        internal void MoveEntity(Entity entity, EntityId newParent, int index)
        {
            SiblingList(Index.ParentOf(entity.Id)).Remove(entity);
            IList<Entity> target = SiblingList(newParent);
            target.Insert(Math.Clamp(index, 0, target.Count), entity);
            Index.SetParent(entity.Id, newParent);
        }
    }
}
