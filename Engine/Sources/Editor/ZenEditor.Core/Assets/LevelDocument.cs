using System;
using System.Collections.Generic;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 開いている 1 レベルの編集セッション。authoritative な編集モデル(<see cref="LevelAsset"/>)+
    /// O(1) 索引(<see cref="LevelIndex"/>)+ 変更世代(<see cref="Revision"/>)を束ね、
    /// <b>唯一の編集入口</b> <see cref="ApplyLocalChange"/> を提供する。全編集はここを通り、Undo 記録・
    /// 索引維持・<see cref="Changed"/> 通知(将来は Dirty/Runtime 送出)を一括で行う。
    ///
    /// EntityId/ComponentId の採番権はこの document。Editor 採番は 1 から単調増加(Runtime レンジ未満)。
    /// </summary>
    public sealed class LevelDocument
    {
        private readonly IUndoService _undo;
        // 編集セッション(id + asset + 未保存状態)は汎用の AssetSession を合成して持つ。
        // LevelDocument はその上にレベル編集(索引・変更コマンド)を足す。
        private readonly AssetSession<LevelAsset> _session;
        private ulong _nextEntityId;
        private ulong _nextComponentId;

        public LevelIndex Index { get; } = new();

        /// <summary>この document の編集セッション(保存はこれを <see cref="IAssetManager.SaveAsync"/> へ渡す)。</summary>
        public IAssetSession Session => _session;

        public LevelAsset Asset => _session.Asset;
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

        public LevelDocument(LevelAsset asset, IUndoService undo)
        {
            if (asset == null)
            {
                throw new ArgumentNullException(nameof(asset));
            }
            _undo = undo ?? throw new ArgumentNullException(nameof(undo));
            // id の正本は LevelAsset 自身(ロード時に AssetManager が設定)。セッションはそれを導出する。
            _session = new AssetSession<LevelAsset>(asset);

            SeedIdsAndAllocators(asset);
            Index.Rebuild(asset);
        }

        // 既存(永続化未対応の現状/モック)で ID 未割当のものへ採番し、採番カウンタを max+1 へ。
        private void SeedIdsAndAllocators(LevelAsset world)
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

            // Undo/Redo 適用中は二重記録しない(IUndoService の redo/undo Action から呼ばれる経路)。
            if (_undo.IsRestoring)
            {
                change.Apply(this);
                RaiseChanged(change);
                return;
            }

            change.Apply(this);
            _undo.Push(
                change.Label,
                // Undo は逆適用(inverted=true)。SceneSync が送信方向を反転して復元させる(Detach 再送を防ぐ)。
                undo: () => { change.Invert(this); RaiseChanged(change, inverted: true); },
                redo: () => { change.Apply(this); RaiseChanged(change); });
            _session.MarkDirty();
            RaiseChanged(change);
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

        private void RaiseChanged(ISceneChange change, bool inverted = false, bool fromRemote = false)
        {
            Revision++;
            Changed?.Invoke(new SceneChangeBatch(new[] { change }, inverted, fromRemote));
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
