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

        /// <summary>
        /// 持ち主 <paramref name="owner"/>(None = レベルのルート)の中にフォルダ <paramref name="path"/> を作り、<paramref name="moveIn"/>
        /// (その持ち主の直下の子だけ有効)を中へ移す。
        /// </summary>
        void CreateFolder(EntityId owner, string path, IReadOnlyList<Entity> moveIn) { }

        /// <summary>フォルダの改名/移動(同じ持ち主の中)。配下のフォルダ・エンティティも付け替える。</summary>
        void MoveFolder(EntityId owner, string oldPath, string newPath) { }

        /// <summary>
        /// フォルダを**中身ごと**消す(中のエンティティ = サブフォルダの中も・子孫も)。<paramref name="alsoEntities"/> も同じ 1 操作で消す。
        /// 選択の解除も同じ Undo。
        /// </summary>
        void DeleteFolders(IReadOnlyList<FolderRef> folders, IReadOnlyList<Entity> alsoEntities) { }

        /// <summary>フォルダを解除する(フォルダだけを外し、中身は 1 つ上へ。エンティティは消さない)。</summary>
        void DissolveFolders(IReadOnlyList<FolderRef> folders) { }

        /// <summary>
        /// entities を持ち主 <paramref name="owner"/>(None = ルート)の直下へ移して(持ち主が違えば親を付け替える)フォルダ
        /// <paramref name="folder"/>(空 = フォルダ無し)へ入れる。<paramref name="index"/> ≥ 0 なら持ち主の子の列のその位置へ並べ、
        /// 負なら持ち主が同じ個体の並びは変えない(付け替えた個体は末尾へ)。
        /// </summary>
        void MoveToFolder(IReadOnlyList<Entity> entities, EntityId owner, string folder, int index) { }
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

        // 可否と変更は EntityEdits(外からの操作 level.entity.reparent と同じ判定。自分や子孫の下へは入れない)。
        public bool CanReparent(Entity entity, Entity? newParent) =>
            _scene.ActiveDocument is { } doc && EntityEdits.ReparentProblem(doc, entity.Id, newParent?.Id ?? EntityId.None) == null;

        // 編集はすべて EntityDocument を通す(索引維持・Undo・Changed 通知が一括で行われる)。
        public void Reparent(Entity entity, Entity? newParent, int index)
        {
            if (_scene.ActiveDocument is { } doc &&
                EntityEdits.PlanReparent(doc, entity.Id, newParent?.Id ?? EntityId.None, index) is { Error: null } plan)
            {
                doc.ApplyLocalChanges(plan.Changes, "Reparent Entity");
            }
        }

        public void DeleteEntities(IReadOnlyList<Entity> entities)
        {
            if (_scene.ActiveDocument is not { } doc || entities.Count == 0)
            {
                return;
            }
            DeleteCore(doc, entities, Array.Empty<ISceneChange>(), label: null);
        }

        // prefix = 先に当てる変更(フォルダの登録を外す等)。label = null なら個体の数から付ける。
        private void DeleteCore(EntityDocument doc, IReadOnlyList<Entity> entities, IReadOnlyList<ISceneChange> prefix, string? label)
        {
            // 親と子を両方選んでいたら親だけ(親の Unlink で子は索引から消えるので、子の DeleteEntity は投げる)。
            entities = entities.Count > 0 ? doc.TopMost(entities) : entities;
            if (entities.Count == 0 && prefix.Count == 0)
            {
                return;
            }
            // 「1 操作 = 1 Undo」。1 件ずつ ApplyLocalChange すると選択数ぶんの履歴が積まれ、
            // Ctrl+Z を 1 回押しても最後の 1 件しか戻らない(=削除が取り消せないように見える)。
            // 削除の意味は document(拡張)が決める: Prefab の配置ルートなら派生ツリー + 配置レコードごと消える。
            var changes = new List<ISceneChange>(prefix);
            foreach (Entity entity in entities)
            {
                changes.AddRange(doc.DeleteChangesFor(entity));
            }
            label ??= entities.Count > 1 ? $"Delete {entities.Count} Entities" : "Delete Entity";

            // 選択の解除も**同じ Undo エントリ**に入れる(消える個体を適用より先に外す)。外からの操作の削除と同じ入口。
            EntityEdits.Apply(doc, changes, label, _selection);
        }

        public void Rename(Entity entity, string newName) =>
            _scene.ActiveDocument?.ApplyLocalChange(new RenameEntity(entity.Id, newName));

        // ===== フォルダ(Docs/Design/OutlinerFolders.md)=====

        public bool CanEditFolders => _scene.ActiveDocument != null;

        public IDisposable? BeginEdit(string label) => _scene.ActiveDocument?.Undo.BeginScope(label);

        public void CreateFolder(EntityId owner, string path, IReadOnlyList<Entity> moveIn)
        {
            if (_scene.ActiveDocument is not { } doc || EntityFolderPath.Normalize(path).Length == 0
                || (owner.IsValid && !doc.Index.TryGetEntity(owner, out _)))
            {
                return;
            }
            var members = moveIn.Where(entity => doc.Index.ParentOf(entity.Id) == owner).ToList();
            doc.ApplyLocalChanges(EntityFolders.Create(owner, path, members), "New Folder");
        }

        public void MoveFolder(EntityId owner, string oldPath, string newPath)
        {
            if (_scene.ActiveDocument is not { } doc || (owner.IsValid && !doc.Index.TryGetEntity(owner, out _)))
            {
                return;
            }
            string label = EntityFolderPath.Parent(EntityFolderPath.Normalize(oldPath))
                == EntityFolderPath.Parent(EntityFolderPath.Normalize(newPath)) ? "Rename Folder" : "Move Folder";
            doc.ApplyLocalChanges(EntityFolders.Move(FolderScope.Of(doc, owner), oldPath, newPath), label);
        }

        public void DeleteFolders(IReadOnlyList<FolderRef> folders, IReadOnlyList<Entity> alsoEntities)
        {
            if (_scene.ActiveDocument is not { } doc || (folders.Count == 0 && alsoEntities.Count == 0))
            {
                return;
            }
            // 消すエンティティ = フォルダの中身 ∪ 明示的に選んだもの(親子の重複は DeleteEntities 側で親だけに)。
            // フォルダの登録を外す変更は、持ち主の個体を消すより**前**に並べる(持ち主ごと消えると外す先が無い。Undo は逆順)。
            var entities = new List<Entity>(alsoEntities);
            var removals = new List<ISceneChange>();
            foreach (FolderRef folder in folders.Distinct())
            {
                if (folder.Owner.IsValid && !doc.Index.TryGetEntity(folder.Owner, out _))
                {
                    continue;
                }
                FolderScope scope = FolderScope.Of(doc, folder.Owner);
                entities.AddRange(EntityFolders.MembersUnder(scope, folder.Path));
                string path = EntityFolderPath.Normalize(folder.Path);
                foreach (string explicitFolder in scope.Explicit.Where(existing => EntityFolderPath.IsSameOrUnder(existing, path)).ToList())
                {
                    removals.Add(new RemoveEntityFolder(folder.Owner, explicitFolder));
                }
            }
            int count = folders.Count + alsoEntities.Count;
            DeleteCore(doc, entities.Distinct().ToList(), removals,
                folders.Count > 0 && alsoEntities.Count == 0
                    ? (folders.Count > 1 ? $"Delete {folders.Count} Folders" : "Delete Folder")
                    : $"Delete {count} Items");
        }

        public void DissolveFolders(IReadOnlyList<FolderRef> folders)
        {
            if (_scene.ActiveDocument is not { } doc || folders.Count == 0)
            {
                return;
            }
            // 深い順に 1 つずつ解除する(親と子を両方選んでいても、各解除は直前の状態に対して組み立てる)。
            using (doc.Undo.BeginScope(folders.Count > 1 ? $"Dissolve {folders.Count} Folders" : "Dissolve Folder"))
            {
                foreach (FolderRef folder in folders
                             .Select(folder => folder with { Path = EntityFolderPath.Normalize(folder.Path) }).Distinct()
                             .OrderByDescending(folder => folder.Path.Count(c => c == EntityFolderPath.Separator)))
                {
                    if (!folder.Owner.IsValid || doc.Index.TryGetEntity(folder.Owner, out _))
                    {
                        doc.ApplyLocalChanges(EntityFolders.Dissolve(FolderScope.Of(doc, folder.Owner), folder.Path), "Dissolve Folder");
                    }
                }
            }
        }

        public void MoveToFolder(IReadOnlyList<Entity> entities, EntityId owner, string folder, int index)
        {
            if (_scene.ActiveDocument is not { } doc || entities.Count == 0
                || (owner.IsValid && !doc.Index.TryGetEntity(owner, out _)))
            {
                return;
            }
            // 付け替えの可否は共通の判定(自分や子孫の下へは入れない。外からの操作 level.entity.reparent と同じ)。1 つでも不可なら何もしない。
            if (entities.Any(entity => EntityEdits.ReparentProblem(doc, entity.Id, owner) != null))
            {
                return;
            }
            // 持ち主の子の並びを模擬しながら index を決める(ReparentEntity は「外してから入れる」ので、手前から抜けた分だけずれる)。
            var changes = new List<ISceneChange>();
            var order = FolderScope.Of(doc, owner).Members.ToList();
            int insertAt = index;
            foreach (Entity entity in entities)
            {
                bool sameOwner = doc.Index.ParentOf(entity.Id) == owner;
                if (index >= 0 || !sameOwner)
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
                    int at = index >= 0 ? Math.Clamp(insertAt, 0, order.Count) : order.Count;
                    order.Insert(at, entity);
                    if (!sameOwner || current != at)
                    {
                        // 親も位置も変わらない個体は変更にしない(PlanReparent の「動かなければ空」と同じ。Undo・dirty を増やさない)。
                        changes.Add(new ReparentEntity(entity.Id, owner, at));
                    }
                    insertAt = at + 1;
                }
            }
            // 持ち主を変えた個体はフォルダが外れる(ReparentEntity)ので、元と同じパスでも入れ直す。
            var moved = entities.Where(entity => doc.Index.ParentOf(entity.Id) != owner).Select(entity => entity.Id).ToHashSet();
            if (moved.Count == 0 && order.SequenceEqual(FolderScope.Of(doc, owner).Members))
            {
                // 1 個ずつは動いても、全体として元の並びに戻る(例: [A,B,C] の A,B を C の直前へ)= 付け替えは変更にしない。
                changes.Clear();
            }
            string normalized = EntityFolderPath.Normalize(folder);
            foreach (Entity entity in entities)
            {
                if (moved.Contains(entity.Id) ? normalized.Length > 0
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
