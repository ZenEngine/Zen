using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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

        // ----- フォルダ(エディタ専用の整理。Docs/Design/OutlinerFolders.md)。既定 = 未対応の供給元 -----

        /// <summary>フォルダ操作ができるか(編集中のドキュメントがある)。</summary>
        bool CanEditFolders => false;

        /// <summary>複数の編集を 1 つの Undo にまとめる(未対応なら null)。</summary>
        IDisposable? BeginEdit(string label) => null;

        /// <summary>フォルダ <paramref name="path"/> を作り、<paramref name="moveIn"/>(ルートのみ)を中へ移す。</summary>
        void CreateFolder(string path, IReadOnlyList<Entity> moveIn) { }

        /// <summary>フォルダの改名/移動。配下のフォルダ・エンティティも付け替える。</summary>
        void MoveFolder(string oldPath, string newPath) { }

        /// <summary>フォルダを解散する(中身は 1 つ上へ。エンティティは消さない)。</summary>
        void DeleteFolders(IReadOnlyList<string> paths) { }

        /// <summary>
        /// entities をルートへ出して(子なら親から外す)フォルダ <paramref name="folder"/>(空 = フォルダ無し)へ入れる。
        /// <paramref name="rootIndex"/> ≥ 0 ならルート列のその位置へ並べ、負ならルートの並びは変えない(子は末尾へ)。
        /// </summary>
        void MoveToFolder(IReadOnlyList<Entity> entities, string folder, int rootIndex) { }
    }

    /// <summary>
    /// <see cref="ISceneService"/>(現在開いているシーン= <see cref="LevelAsset"/>)をアウトライナーへ
    /// 橋渡しする。シーンが切り替わると <see cref="Changed"/> を発火して再取得を促す。
    /// Reparent は LevelAsset のエンティティツリーを直接更新する。
    /// </summary>
    internal sealed class SceneOutlinerDataSource : IOutlinerDataSource
    {
        private readonly ISceneService _scene;

        private readonly ISelectionService? _selection;

        public SceneOutlinerDataSource(ISceneService scene, ISelectionService? selection = null)
        {
            _scene = scene;
            _selection = selection;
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
            // 親と子を両方選んでいたら親だけ(親の Unlink で子は索引から消えるので、子の DeleteEntity は投げる)。
            entities = doc.TopMost(entities);
            if (entities.Count == 0)
            {
                return;
            }
            // 「1 操作 = 1 Undo」。1 件ずつ ApplyLocalChange すると選択数ぶんの履歴が積まれ、
            // Ctrl+Z を 1 回押しても最後の 1 件しか戻らない(=削除が取り消せないように見える)。
            // 削除の意味は document(拡張)が決める: Prefab の配置ルートなら派生ツリー + 配置レコードごと消える。
            var changes = new List<ISceneChange>(entities.Count);
            foreach (Entity entity in entities)
            {
                changes.AddRange(doc.DeleteChangesFor(entity));
            }
            string label = entities.Count > 1 ? $"Delete {entities.Count} Entities" : "Delete Entity";

            // 選択の解除も**同じ Undo エントリ**に入れる。選択は履歴に積まれる(Selection Change)ので、削除に任せると
            // 行が消えた後の選択解除が別エントリとして後ろに積まれ、Ctrl+Z 1 回では選択だけが戻って個体が戻らない。
            // 先に外しておけば、行が消えた後の publish は「変化なし」で記録されない。Undo は 個体の復元 → 再選択 の順。
            using (doc.Undo.BeginScope(label))
            {
                if (_selection != null)
                {
                    var doomed = new HashSet<Entity>(ReferenceEqualityComparer.Instance);
                    foreach (Entity entity in entities)
                    {
                        CollectSubtree(entity, doomed);
                    }
                    _selection.SetSelection(
                        _selection.Selection.Where(item => item is not Entity selected || !doomed.Contains(selected)).ToList());
                }
                doc.ApplyLocalChanges(changes, label);
            }
        }

        private static void CollectSubtree(Entity entity, HashSet<Entity> into)
        {
            into.Add(entity);
            foreach (Entity child in entity.Children)
            {
                CollectSubtree(child, into);
            }
        }

        public void Rename(Entity entity, string newName) =>
            _scene.ActiveDocument?.ApplyLocalChange(new RenameEntity(entity.Id, newName));

        // ===== フォルダ(Docs/Design/OutlinerFolders.md)=====

        public bool CanEditFolders => _scene.ActiveDocument != null;

        public IDisposable? BeginEdit(string label) => _scene.ActiveDocument?.Undo.BeginScope(label);

        public void CreateFolder(string path, IReadOnlyList<Entity> moveIn)
        {
            if (_scene.ActiveDocument is not { } doc || EntityFolderPath.Normalize(path).Length == 0)
            {
                return;
            }
            var roots = moveIn.Where(entity => !doc.Index.ParentOf(entity.Id).IsValid).ToList();
            doc.ApplyLocalChanges(EntityFolders.Create(path, roots), "New Folder");
        }

        public void MoveFolder(string oldPath, string newPath)
        {
            if (_scene.ActiveDocument is not { } doc)
            {
                return;
            }
            string label = EntityFolderPath.Parent(EntityFolderPath.Normalize(oldPath))
                == EntityFolderPath.Parent(EntityFolderPath.Normalize(newPath)) ? "Rename Folder" : "Move Folder";
            doc.ApplyLocalChanges(EntityFolders.Move(doc.Asset, oldPath, newPath), label);
        }

        public void DeleteFolders(IReadOnlyList<string> paths)
        {
            if (_scene.ActiveDocument is not { } doc || paths.Count == 0)
            {
                return;
            }
            // 深い順に 1 つずつ解散する(親と子を両方選んでいても、各解散は直前の状態に対して組み立てる)。
            using (doc.Undo.BeginScope(paths.Count > 1 ? $"Delete {paths.Count} Folders" : "Delete Folder"))
            {
                foreach (string path in paths.Select(EntityFolderPath.Normalize).Distinct()
                             .OrderByDescending(p => p.Count(c => c == EntityFolderPath.Separator)))
                {
                    doc.ApplyLocalChanges(EntityFolders.Dissolve(doc.Asset, path), "Delete Folder");
                }
            }
        }

        public void MoveToFolder(IReadOnlyList<Entity> entities, string folder, int rootIndex)
        {
            if (_scene.ActiveDocument is not { } doc || entities.Count == 0)
            {
                return;
            }
            // ルートの並びを模擬しながら index を決める(ReparentEntity は「外してから入れる」ので、手前から抜けた分だけずれる)。
            var changes = new List<ISceneChange>();
            var order = doc.Asset.Entities.ToList();
            int insertAt = rootIndex;
            foreach (Entity entity in entities)
            {
                bool isRoot = !doc.Index.ParentOf(entity.Id).IsValid;
                if (rootIndex >= 0 || !isRoot)
                {
                    int current = order.IndexOf(entity);
                    if (current >= 0)
                    {
                        order.RemoveAt(current);
                        if (current < insertAt)
                        {
                            insertAt--;
                        }
                    }
                    int index = rootIndex >= 0 ? Math.Clamp(insertAt, 0, order.Count) : order.Count;
                    order.Insert(index, entity);
                    changes.Add(new ReparentEntity(entity.Id, EntityId.None, index));
                    insertAt = index + 1;
                }
            }
            // 親を付け替えた個体はフォルダが外れる(ReparentEntity)ので、元と同じパスでも入れ直す。
            var reparented = changes.OfType<ReparentEntity>().Select(change => change.Entity).ToHashSet();
            string normalized = EntityFolderPath.Normalize(folder);
            foreach (Entity entity in entities)
            {
                if (reparented.Contains(entity.Id) ? normalized.Length > 0
                    : !string.Equals(entity.FolderPath, normalized, StringComparison.Ordinal))
                {
                    changes.Add(new SetEntityFolder(entity.Id, normalized));
                }
            }
            if (changes.Count > 0)
            {
                doc.ApplyLocalChanges(changes, "Move to Folder");
            }
        }
    }
}
