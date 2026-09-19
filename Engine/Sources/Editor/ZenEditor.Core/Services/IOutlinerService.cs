using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// アウトライナーへシーン(レベル)を供給する seam。
    /// 既定は <see cref="SceneOutlinerDataSource"/>(<see cref="ISceneService"/> 駆動)。
    /// アウトライナーはここから得た <see cref="LevelAsset"/> / <see cref="Entity"/> を直接ラップする。
    /// </summary>
    public interface IOutlinerDataSource
    {
        /// <summary>現在のレベル(= 開いているシーン)。未オープンなら null。</summary>
        LevelAsset? Level { get; }

        /// <summary>供給元そのものが入れ替わったとき(シーン切替など)。アウトライナーは全再構築する。</summary>
        event Action? Changed;

        /// <summary>同一シーン内で編集が適用されたときの差分。アウトライナーは該当ノードだけ更新する。</summary>
        event Action<SceneChangeBatch>? Edited;

        /// <summary>選択中エンティティを Model/ランタイム側へ反映する。</summary>
        void SetSelectedEntities(IReadOnlyList<Entity> entities);

        /// <summary>
        /// entity を newParent(null=ルート) 配下へ移動してよいか、Model 層が判断する。
        /// 実エンジン連携時はここでアタッチ可否(型制約・ロック等)を検証する。
        /// </summary>
        bool CanReparent(Entity entity, Entity? newParent);

        /// <summary>
        /// entity を newParent(null=ルート) の index 位置へ移動し、Model/ランタイム側を更新する。
        /// 検証は呼び出し前に <see cref="CanReparent"/> で済んでいる前提。
        /// </summary>
        void Reparent(Entity entity, Entity? newParent, int index);

        /// <summary>entities をシーンから削除し、Model/ランタイム側を更新する(子も一緒に消える)。</summary>
        void DeleteEntities(IReadOnlyList<Entity> entities);

        /// <summary>entity の表示名を変更し、Model/ランタイム側を更新する(Undo 可能)。</summary>
        void Rename(Entity entity, string newName);
    }

    /// <summary>
    /// <see cref="ISceneService"/>(現在開いているシーン= <see cref="LevelAsset"/>)をアウトライナーへ
    /// 橋渡しする。シーンが切り替わると <see cref="Changed"/> を発火して再取得を促す。
    /// Reparent は LevelAsset のエンティティツリーを直接更新する。
    /// </summary>
    internal sealed class SceneOutlinerDataSource : IOutlinerDataSource
    {
        private readonly ISceneService _scene;

        public SceneOutlinerDataSource(ISceneService scene)
        {
            _scene = scene;
            // シーン切替=全再構築。同一シーン内の編集=差分(Edited)で該当ノードだけ更新する。
            _scene.ActiveSceneChanged += () => Changed?.Invoke();
            _scene.Edited += batch => Edited?.Invoke(batch);
        }

        public event Action? Changed;

        public event Action<SceneChangeBatch>? Edited;

        // レベル表示名は LevelAsset.Name(空なら LevelTreeItemViewModel が "Level" フォールバック)。
        public LevelAsset? Level => _scene.ActiveScene;

        public void SetSelectedEntities(IReadOnlyList<Entity> entities) { }

        public bool CanReparent(Entity entity, Entity? newParent) => _scene.ActiveDocument != null;

        // 編集はすべて EntityDocument.ApplyLocalChange を通す(索引維持・Undo・Changed 通知が一括で行われる)。
        public void Reparent(Entity entity, Entity? newParent, int index) =>
            _scene.ActiveDocument?.ApplyLocalChange(
                new ReparentEntity(entity.Id, newParent?.Id ?? EntityId.None, index));

        public void DeleteEntities(IReadOnlyList<Entity> entities)
        {
            if (_scene.ActiveDocument is not { } doc || entities.Count == 0)
            {
                return;
            }
            // 「1 操作 = 1 Undo」。1 件ずつ ApplyLocalChange すると選択数ぶんの履歴が積まれ、
            // Ctrl+Z を 1 回押しても最後の 1 件しか戻らない(=削除が取り消せないように見える)。
            var changes = new List<ISceneChange>(entities.Count);
            foreach (Entity entity in entities)
            {
                changes.Add(new DeleteEntity(entity.Id));
            }
            doc.ApplyLocalChanges(changes, entities.Count > 1 ? $"Delete {entities.Count} Entities" : "Delete Entity");
        }

        public void Rename(Entity entity, string newName) =>
            _scene.ActiveDocument?.ApplyLocalChange(new RenameEntity(entity.Id, newName));
    }
}
