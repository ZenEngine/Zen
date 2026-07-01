using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// アウトライナーへシーン(レベル)を供給する seam。
    /// 既定は <see cref="SceneOutlinerDataSource"/>(<see cref="ISceneService"/> 駆動)。
    /// アウトライナーはここから得た <see cref="WorldAsset"/> / <see cref="Entity"/> を直接ラップする。
    /// </summary>
    public interface IOutlinerDataSource
    {
        /// <summary>現在のレベル(= 開いているシーン)。未オープンなら null。</summary>
        WorldAsset? Level { get; }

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

    /// <summary>データ供給元が未接続のときの既定実装。レベル無し・DnD 不可。</summary>
    public sealed class EmptyOutlinerDataSource : IOutlinerDataSource
    {
        public WorldAsset? Level => null;

        public event Action? Changed { add { } remove { } }

        public event Action<SceneChangeBatch>? Edited { add { } remove { } }

        public void SetSelectedEntities(IReadOnlyList<Entity> entities) { }

        public bool CanReparent(Entity entity, Entity? newParent) => false;

        public void Reparent(Entity entity, Entity? newParent, int index) { }

        public void DeleteEntities(IReadOnlyList<Entity> entities) { }

        public void Rename(Entity entity, string newName) { }
    }

    /// <summary>
    /// <see cref="ISceneService"/>(現在開いているシーン= <see cref="WorldAsset"/>)をアウトライナーへ
    /// 橋渡しする。シーンが切り替わると <see cref="Changed"/> を発火して再取得を促す。
    /// Reparent は WorldAsset のエンティティツリーを直接更新する。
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

        // レベル表示名は WorldAsset.Name(空なら LevelTreeItemViewModel が "Level" フォールバック)。
        public WorldAsset? Level => _scene.ActiveScene;

        public void SetSelectedEntities(IReadOnlyList<Entity> entities) { }

        public bool CanReparent(Entity entity, Entity? newParent) => _scene.ActiveDocument != null;

        // 編集はすべて WorldDocument.ApplyLocalChange を通す(索引維持・Undo・Changed 通知が一括で行われる)。
        public void Reparent(Entity entity, Entity? newParent, int index) =>
            _scene.ActiveDocument?.ApplyLocalChange(
                new ReparentEntity(entity.Id, newParent?.Id ?? EntityId.None, index));

        public void DeleteEntities(IReadOnlyList<Entity> entities)
        {
            if (_scene.ActiveDocument is not { } doc)
            {
                return;
            }
            foreach (Entity entity in entities)
            {
                doc.ApplyLocalChange(new DeleteEntity(entity.Id));
            }
        }

        public void Rename(Entity entity, string newName) =>
            _scene.ActiveDocument?.ApplyLocalChange(new RenameEntity(entity.Id, newName));
    }
}
