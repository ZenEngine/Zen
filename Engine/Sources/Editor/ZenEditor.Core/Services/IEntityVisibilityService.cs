using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// エンティティ可視性のエディタ側サービス(Docs/Design/EntityVisibility.md §5-1)。
    /// <para>
    /// 2 つの入力と 1 つの導出値を扱う:
    ///  - 永続の <see cref="Entity.Visible"/>(document の状態。<c>SetEntityVisible</c> で Undo 可・Dirty・保存/cook に乗る)
    ///  - 一時の EditorHidden(Outliner の目アイコン)。**document に入れない**(Undo 履歴を汚さず Dirty にしない・
    ///    保存しない・PIE 世界へ複製しない)。このサービスがレベル(アクティブシーン)単位で保持し、シーン切替で破棄する。
    ///  - VisibleInHierarchy = Visible &amp;&amp; !EditorHidden &amp;&amp; parent.VisibleInHierarchy。真実はランタイム(World)だが、
    ///    ランタイム未接続でも UI が動くよう同じ式をここでも導出する(表示専用)。
    /// </para>
    /// ランタイムへの反映は SceneSyncService が <see cref="EditorHiddenChanged"/> を購読して行う。
    /// </summary>
    public interface IEntityVisibilityService
    {
        /// <summary>自分の一時非表示(入力ビット。祖先の状態は含まない)。</summary>
        bool IsEditorHidden(EntityId id);

        /// <summary>一時非表示を設定する(変化がなければ no-op・通知なし)。</summary>
        void SetEditorHidden(EntityId id, bool hidden);

        /// <summary>複数まとめて設定する(変化のあった id だけ 1 回の通知にまとめる)。</summary>
        void SetEditorHidden(IReadOnlyList<EntityId> ids, bool hidden);

        /// <summary>全ての一時非表示を解除する(永続フラグは触らない)。</summary>
        void ShowAll();

        /// <summary>一時非表示中のエンティティ id 群。</summary>
        IReadOnlyCollection<EntityId> HiddenEntities { get; }

        /// <summary>階層合成済みの可視性(自分の永続/一時フラグ AND 祖先の合成値)。親はアクティブ document の索引で辿る。</summary>
        bool IsVisibleInHierarchy(Entity entity);

        /// <summary>一時非表示が変わった id 群(サブツリーの合成値も変わり得る。購読側はサブツリーを再評価する)。</summary>
        event Action<IReadOnlyList<EntityId>>? EditorHiddenChanged;
    }

    /// <summary>
    /// <see cref="IEntityVisibilityService"/> の既定実装。アクティブシーン(<see cref="ISceneService"/>)の切替で
    /// 一時非表示を全て破棄する(レベル単位の状態。将来 Saved/ へ永続化するならここで閉じる)。
    /// </summary>
    public sealed class EntityVisibilityService : IEntityVisibilityService
    {
        private readonly ISceneService? _scene;
        private readonly HashSet<EntityId> _hidden = new();

        public EntityVisibilityService(ISceneService? scene = null)
        {
            _scene = scene;
            if (_scene != null)
            {
                _scene.ActiveSceneChanged += OnActiveSceneChanged;
            }
        }

        public event Action<IReadOnlyList<EntityId>>? EditorHiddenChanged;

        public IReadOnlyCollection<EntityId> HiddenEntities => _hidden;

        public bool IsEditorHidden(EntityId id) => _hidden.Contains(id);

        public void SetEditorHidden(EntityId id, bool hidden) => SetEditorHidden(new[] { id }, hidden);

        public void SetEditorHidden(IReadOnlyList<EntityId> ids, bool hidden)
        {
            var changed = new List<EntityId>();
            foreach (EntityId id in ids)
            {
                if (id == EntityId.None)
                {
                    continue;
                }
                bool applied = hidden ? _hidden.Add(id) : _hidden.Remove(id);
                if (applied)
                {
                    changed.Add(id);
                }
            }
            if (changed.Count > 0)
            {
                EditorHiddenChanged?.Invoke(changed);
            }
        }

        public void ShowAll()
        {
            if (_hidden.Count == 0)
            {
                return;
            }
            var changed = new List<EntityId>(_hidden);
            _hidden.Clear();
            EditorHiddenChanged?.Invoke(changed);
        }

        public bool IsVisibleInHierarchy(Entity entity) => IsVisibleInHierarchy(entity, _scene?.ActiveDocument);

        /// <summary>document を明示して合成する(テスト/シーン非依存の呼び出し用)。null なら親を辿らない。</summary>
        public bool IsVisibleInHierarchy(Entity entity, EntityDocument? document)
        {
            Entity? current = entity;
            // 祖先チェーンを上がりながら AND。索引に無い(モック等)場合は自分だけで判定する。
            while (current != null)
            {
                if (!current.Visible || _hidden.Contains(current.Id))
                {
                    return false;
                }
                if (document == null)
                {
                    return true;
                }
                EntityId parentId = document.Index.ParentOf(current.Id);
                if (parentId == EntityId.None || !document.Index.TryGetEntity(parentId, out Entity parent))
                {
                    return true;
                }
                current = parent;
            }
            return true;
        }

        private void OnActiveSceneChanged()
        {
            // 別シーン=別の id 空間。一時状態は持ち越さない(通知は不要: 購読側も全再構築する)。
            _hidden.Clear();
        }
    }
}
