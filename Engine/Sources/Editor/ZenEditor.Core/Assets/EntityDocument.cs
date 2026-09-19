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

        public LevelIndex Index { get; } = new();

        /// <summary>この document の編集セッション(保存はこれを <see cref="IAssetManager.SaveAsync"/> へ渡す)。</summary>
        public IAssetSession Session => _session;

        public EntityAsset Asset => _session.Asset;
        public AssetId AssetId => _session.AssetId;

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

        public EntityDocument(EntityAsset asset, IUndoRedo undo,
            IEnumerable<IEntityDocumentExtension>? extensions = null)
        {
            if (asset == null)
            {
                throw new ArgumentNullException(nameof(asset));
            }
            _undo = undo ?? throw new ArgumentNullException(nameof(undo));
            // id の正本は EntityAsset 自身(ロード時に AssetManager が設定)。セッションはそれを導出する。
            _session = new AssetSession<EntityAsset>(asset);
            _extensions = extensions?.ToArray() ?? Array.Empty<IEntityDocumentExtension>();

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

        private void HydrateExtensions()
        {
            foreach (IEntityDocumentExtension extension in _extensions)
            {
                byte[]? data = Asset.Extensions
                    .FirstOrDefault(e => string.Equals(e.Kind, extension.Kind, StringComparison.Ordinal))?.Data;
                extension.Hydrate(this, data);
            }
        }

        private void CaptureExtensions()
        {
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

        // 既存(永続化未対応の現状/モック)で ID 未割当のものへ採番し、採番カウンタを max+1 へ。
        private void SeedIdsAndAllocators(EntityAsset world)
        {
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
            if (entity.Id.IsValid && !entity.Id.IsRuntimeSpawned)
            {
                _nextEntityId = Math.Max(_nextEntityId, entity.Id.Value);
            }
            foreach (ComponentInstance c in entity.Components)
            {
                if (c.Id.IsValid && !c.Id.IsRuntimeSpawned)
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

        // モデルへの適用と通知を分離する。通知は履歴の記録/カーソルの更新後に呼ばれるので、
        // Outliner や SceneSync の例外を「モデルの復元失敗」として扱わない。
        private sealed class SceneUndoChange(
            EntityDocument document, IReadOnlyList<ISceneChange> changes, string label)
            : IUndoChange, IUndoChangeNotification
        {
            public string Label => label;
            public bool AffectsContent => true;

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
                try { document.RaiseChanged(changes, origin is UndoOrigin.Undo or UndoOrigin.Rollback); }
                catch (Exception exception) { (failures ??= new()).Add(exception); }
                if (failures != null)
                {
                    throw new AggregateException("Scene change observers failed.", failures);
                }
            }
        }

        /// <summary>
        /// 未保存にする。構造変更(ApplyLocalChange)は自動で立つが、プロパティ編集など document の
        /// 変更コマンドを経由しない編集(detail panel の slot 書込み + memento undo)から明示的に呼ぶ。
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
            Revision++;
            PublishChanged(new SceneChangeBatch(changes, Inverted: false, FromRemote: false, FromDerived: true));
        }

        private void RaiseChanged(ISceneChange change, bool inverted = false, bool fromRemote = false)
        {
            Revision++;
            PublishChanged(new SceneChangeBatch(new[] { change }, inverted, fromRemote));
        }

        private void RaiseChanged(IReadOnlyList<ISceneChange> changes, bool inverted = false)
        {
            Revision++;
            PublishChanged(new SceneChangeBatch(changes, inverted));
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

        internal int IndexInParent(EntityId id)
        {
            EntityId parent = Index.ParentOf(id);
            return SiblingList(parent).IndexOf(GetEntity(id));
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
