using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Selection;
using Avalonia.Controls.Templates;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.SceneOutliner.Views;

namespace ZenEditor.SceneOutliner.ViewModels
{
    public partial class SceneOutlinerViewModel : ObservableObject, ISelectionSource, System.IDisposable
    {
        private bool _disposed;
        private readonly Action _onDataSourceChanged;
        private readonly Action<SceneChangeBatch> _onDataSourceEdited;

        private readonly ObservableCollection<AbstractSceneOutlinerTreeItem> _rootItems = new();
        public ObservableCollection<AbstractSceneOutlinerTreeItem> SelectedItems { get; } = new();

        /// <summary>
        /// TreeDataGrid の列付き階層ソース。View が <c>Source="{Binding Source}"</c> で結ぶ。
        /// セルの見た目とバインドは XAML(<see cref="Views.OutlinerItemCell"/>)側に置き、ここは
        /// 列構成(TreeDataGrid の制約上コードが必要)だけを宣言する。
        /// </summary>
        public HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem> Source { get; }

        private readonly IOutlinerDataSource _dataSource;
        private readonly ISelectionService? _selection;
        private readonly IEntityActivationService? _activation;
        private readonly IEntityVisibilityService? _visibility;
        private readonly ICommandRegistry? _commands;
        private readonly Action<IReadOnlyList<EntityId>>? _onEditorHiddenChanged;

        /// <summary>行ダブルクリックで起動するコマンド(F キーと同じ「選択をビューポートに収める」)。</summary>
        public const string ActivateFrameCommandId = "Viewport.FrameSelected";

        // 据え置きツリー: Entity 1つ = VM ノード1つを使い回す。検索や Reparent で作り直さないので、
        // 展開状態(IsExpanded)はノード自身に乗ったまま保たれる。Populate は「可視集合の増分同期」だけを行う。
        // キーは安定 EntityId(document 採番)。削除差分で id から prune できる(参照キーだとリークする)。
        private readonly Dictionary<EntityId, EntityTreeItemViewModel> _entityNodes = new();
        private LevelTreeItemViewModel? _levelNode;

        // フォルダ行も (持ち主, パス) → 据え置きノード(展開状態を保つ)。改名/移動は VM がキーを付け替える(RekeyFolders)。
        private readonly Dictionary<FolderRef, FolderTreeItem> _folderNodes = new();

        // 新規フォルダ: 行ができたら選択して名前の入力を始める(作成 → 反映は Dispatcher 経由で後から来る)。
        private FolderRef? _pendingFolderRename;

        // 検索のために一時展開したノードの「元の IsExpanded」。フィルタ解除時に戻す(検索後に開きっぱなしを防ぐ)。
        private readonly Dictionary<AbstractSceneOutlinerTreeItem, bool> _revealedExpansion = new();

        // アセットドロップ(コンテンツブラウザ → アウトライナー)の実体化先。アセットの中身は知らず、
        // 型 ID で扱えるかを聞いて委譲するだけ(Prefab 等の実装は所有モジュールが DI 登録する)。
        private ISceneAssetSpawner[] _spawners = System.Array.Empty<ISceneAssetSpawner>();

        /// <summary>ドラッグ中のペイロードを受け取れるか(1 件でも実体化できる型があれば可)。</summary>
        public bool CanDropAssets(string? payload) =>
            AssetDragPayload.Decode(payload).Any(a => _spawners.Any(s => s.CanSpawn(a.TypeId)));

        /// <summary>
        /// アセットペイロードを実体化する。<paramref name="target"/> がエンティティ行ならその子として、
        /// それ以外(空き領域/レベル行)はルート末尾へ。1 件でも成功したら true。
        /// </summary>
        public bool DropAssets(string? payload, AbstractSceneOutlinerTreeItem? target)
        {
            FolderTreeItem? folderTarget = target as FolderTreeItem;
            EntityId parent = (target as EntityTreeItemViewModel)?.Entity.Id ?? folderTarget?.FolderOwner ?? EntityId.None;
            var spawned = new System.Collections.Generic.List<object>();
            // フォルダ行へ落としたら、フォルダの持ち主の下に生成してそのフォルダへ入れる(生成とフォルダ入れで 1 Undo)。
            string? folder = folderTarget?.Path;
            using (folder != null ? _dataSource.BeginEdit("Place in Folder") : null)
            {
                foreach ((AssetId id, AssetTypeId typeId) in AssetDragPayload.Decode(payload))
                {
                    foreach (ISceneAssetSpawner spawner in _spawners)
                    {
                        if (spawner.CanSpawn(typeId)
                            && spawner.Spawn(id, typeId, parent, index: -1) is { } entity)
                        {
                            spawned.Add(entity);
                            break;
                        }
                    }
                }
                if (folder != null)
                {
                    _dataSource.MoveToFolder(spawned.OfType<Entity>().ToList(), parent, folder, index: -1);
                }
            }
            // 生成 → 選択(共通挙動)。source=null で自分の行選択にも反映させる(this だと watcher が無視する)。
            if (spawned.Count > 0)
            {
                _selection?.SetSelection(spawned, source: null);
            }
            return spawned.Count > 0;
        }

        /// <summary>検索フィルタ。一致するアイテムとその祖先のみ表示する。</summary>
        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        public SceneOutlinerViewModel(
            IOutlinerDataSource dataSource,
            ISelectionService? selection = null,
            System.Collections.Generic.IEnumerable<ISceneAssetSpawner>? spawners = null,
            IEntityActivationService? activation = null,
            IEntityVisibilityService? visibility = null,
            ICommandRegistry? commands = null)
        {
            _dataSource = dataSource;
            _selection = selection;
            _activation = activation;
            _visibility = visibility;
            _commands = commands;
            if (_visibility != null)
            {
                // 目アイコン(一時非表示)の変化 → 影響サブツリーの表示だけ更新(構造は不変)。
                _onEditorHiddenChanged = ids => Dispatcher.UIThread.Post(() =>
                {
                    if (_disposed)
                    {
                        return;
                    }
                    foreach (EntityId id in ids)
                    {
                        if (_entityNodes.TryGetValue(id, out EntityTreeItemViewModel? node))
                        {
                            RefreshVisibilitySubtree(node.Entity);
                        }
                    }
                    RefreshFolderVisibility();
                });
                _visibility.EditorHiddenChanged += _onEditorHiddenChanged;
            }
            _spawners = spawners?.ToArray() ?? System.Array.Empty<ISceneAssetSpawner>();
            if (_selection != null)
            {
                // モデル層の選択を購読し、外部(ランタイムのピッキング等)からの変更を行へ反映する。
                _selection.Changed += OnModelSelectionChanged;
            }
            // 供給元が入れ替わる(シーン切替)= 別シーンなのでノードキャッシュを捨てて全再構築する。
            // Dispatcher 経由なので、購読解除後に届く積み残しは _disposed で捨てる。
            _onDataSourceChanged = () => Dispatcher.UIThread.Post(() =>
            {
                if (_disposed)
                {
                    return;
                }
                _entityNodes.Clear();
                _folderNodes.Clear();
                _revealedExpansion.Clear();
                _levelNode = null;
                _pendingFolderRename = null;
                Populate();
            });
            _dataSource.Changed += _onDataSourceChanged;
            // 同一シーン内の編集 = 差分。改名は該当ノードの表示だけ、構造変更はキャッシュを保ったまま Populate
            // (ノード=据え置き → 展開状態を保持。3万件でも VM 全再生成しない)。
            _onDataSourceEdited = batch => Dispatcher.UIThread.Post(() =>
            {
                if (!_disposed)
                {
                    ApplyEdit(batch);
                }
            });
            _dataSource.Edited += _onDataSourceEdited;

            Populate();

            Source = new HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem>(_rootItems)
            {
                Columns =
                {
                    // 一番左: 可視トグル(目アイコン)。見た目・状態切替は XAML セル側で完結する。
                    new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                        null,
                        new FuncDataTemplate<AbstractSceneOutlinerTreeItem>((_, _) => new OutlinerVisibilityCell()),
                        null,
                        new GridLength(26, GridUnitType.Pixel)),
                    // 「Name」列: エクスパンダ + XAML セル(表示/編集の切替・バインドは OutlinerItemCell 側)。
                    // 幅は Star(伸縮)。Auto だと内容幅で居座り、パネルを狭めたとき最後の Type 列を
                    // 右へ押し出して見えなくしてしまうため。比重を大きめ(3)にして Name を主に伸縮させる。
                    new HierarchicalExpanderColumn<AbstractSceneOutlinerTreeItem>(
                        new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                            "Name",
                            new FuncDataTemplate<AbstractSceneOutlinerTreeItem>((_, _) => new OutlinerItemCell()),
                            null,
                            new GridLength(3, GridUnitType.Star)),
                        x => x.Children,
                        null,
                        x => x.IsExpanded),
                    // 最後の列。Star 幅でパネルの残り幅を埋めつつ、最小幅は確保する(潰れ防止)。
                    new TextColumn<AbstractSceneOutlinerTreeItem, string>(
                        "Type", x => x.TypeLabel, new GridLength(1, GridUnitType.Star),
                        new TextColumnOptions<AbstractSceneOutlinerTreeItem>
                        {
                            MinWidth = new GridLength(80, GridUnitType.Pixel),
                        }),
                },
            };

            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SingleSelect = false;
                rowSelection.SelectionChanged += OnRowSelectionChanged;
            }

            // 後から開いたペインも、現在のモデル選択を最初から映す(選択済みの状態で New Outliner した場合)。
            if (_selection != null && _selection.Selection.Count > 0)
            {
                OnModelSelectionChanged(source: null);
            }
        }

        /// <summary>ペインを閉じたとき。singleton(データ源/選択サービス/行選択)への購読を全て外す。</summary>
        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            if (_selection != null)
            {
                _selection.Changed -= OnModelSelectionChanged;
            }
            _dataSource.Changed -= _onDataSourceChanged;
            _dataSource.Edited -= _onDataSourceEdited;
            if (_visibility != null && _onEditorHiddenChanged != null)
            {
                _visibility.EditorHiddenChanged -= _onEditorHiddenChanged;
            }
            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SelectionChanged -= OnRowSelectionChanged;
            }
        }

        /// <summary>ルートが空かどうか（プレースホルダ表示の制御用）。</summary>
        public bool IsEmpty => _rootItems.Count == 0;

        /// <summary>
        /// 編集差分を据え置きツリーへ反映する。改名は該当ノードの表示だけ更新(O(1))、構造変更
        /// (作成/削除/付け替え)はノードキャッシュを保ったまま <see cref="Populate"/>(展開状態を保持)。
        /// 供給元(シーン)が入れ替わる場合は <see cref="_dataSource"/>.Changed が全再構築するので、ここは来ない。
        /// </summary>
        private void ApplyEdit(SceneChangeBatch batch)
        {
            bool structural = false;
            foreach (ISceneChange change in batch.Changes)
            {
                switch (change.Kind)
                {
                    case SceneChangeKind.Renamed:
                        // 表示だけ更新(O(1))。Undo 経由の改名もここで反映される。
                        if (_entityNodes.TryGetValue(change.Entity, out EntityTreeItemViewModel? node))
                        {
                            node.RefreshName();
                        }
                        break;

                    case SceneChangeKind.Deleted:
                        // 据え置きノードを破棄してから構造同期(残すとシーン切替まで溜まる=リーク)。
                        _entityNodes.Remove(change.Entity);
                        structural = true;
                        break;

                    case SceneChangeKind.ComponentChanged:
                        if (_entityNodes.TryGetValue(change.Entity, out EntityTreeItemViewModel? componentNode))
                        {
                            componentNode.RefreshIcon();
                        }
                        break;

                    case SceneChangeKind.VisibilityChanged:
                        // 永続フラグの変更(Details / Undo)。子孫の合成値も変わるのでサブツリーを再通知する。
                        if (_entityNodes.TryGetValue(change.Entity, out EntityTreeItemViewModel? visibilityNode))
                        {
                            RefreshVisibilitySubtree(visibilityNode.Entity);
                        }
                        RefreshFolderVisibility();
                        break;

                    case SceneChangeKind.FolderChanged:
                        structural = true; // フォルダの出し入れ/改名 = 行の並びが変わる
                        break;

                    default: // Created / Reparented
                        structural = true;
                        break;
                }
            }

            if (structural)
            {
                // フォルダ行の選択はモデル選択(エンティティだけ)に載らないので、行を引き直す前に覚えておく。
                var keptFolders = SelectedItems.OfType<FolderTreeItem>().ToList();

                Populate(); // キャッシュ非クリア → ノード据え置き(展開状態保持)、構造だけ最小差分で同期
                RefreshFolderVisibility();

                // 新規フォルダ: その行だけを選んで名前の入力を始める。
                FolderTreeItem? renameFolder = null;
                if (_pendingFolderRename is { } pending && _folderNodes.TryGetValue(pending, out FolderTreeItem? created))
                {
                    renameFolder = created;
                    keptFolders = new List<FolderTreeItem> { created }; // モデル選択は CreateFolder が同じ Undo 内で空にしてある
                }
                _pendingFolderRename = null;

                // モデル選択を行へ再適用する。選択サービス(同期)とツリー反映(Post)の順序は保証されない —
                // D&D 配置のように「生成 → 即選択 publish」だと、publish 時点では新エンティティの行が
                // まだ無く突き合わせが空振りする。行が揃った今、真実(モデル選択)から引き直す。
                OnModelSelectionChanged(source: null, keptFolders.Where(_folderNodes.ContainsValue).ToList());
                renameFolder?.BeginRename();
            }
        }

        partial void OnSearchTextChanged(string value) => Populate();

        /// <summary>
        /// 据え置きツリーへ検索フィルタを反映する(作り直さない)。ノードは <see cref="_entityNodes"/> で使い回し、
        /// 各ノードの可視な子だけを <see cref="AbstractSceneOutlinerTreeItem.Children"/> へ増分同期する。
        /// 展開状態はノードが持つので保たれる。シーン切替時のみ呼び出し側がキャッシュを捨てて作り直す。
        /// </summary>
        public void Populate()
        {
            string? filter = string.IsNullOrWhiteSpace(SearchText) ? null : SearchText;

            // フィルタ解除なら、検索のために一時展開したノードを元の状態へ戻す(検索後に開きっぱなしを防ぐ)。
            if (filter == null && _revealedExpansion.Count > 0)
            {
                foreach (KeyValuePair<AbstractSceneOutlinerTreeItem, bool> kv in _revealedExpansion)
                {
                    kv.Key.IsExpanded = kv.Value;
                }
                _revealedExpansion.Clear();
            }

            LevelAsset? level = _dataSource.Level;
            if (level == null)
            {
                SyncList(_rootItems, EmptyItems, null);
                OnPropertyChanged(nameof(IsEmpty));
            OnPropertyChanged(nameof(CanCreateFolder));
                return;
            }

            _levelNode ??= new LevelTreeItemViewModel(level) { IsExpanded = true };

            // フォルダ: 持ち主(レベル / 各エンティティ)ごとに パス → 直下のフォルダ / 直下のエンティティ。
            // 消えたフォルダのノードは組み立ての後で捨てる(どの持ち主のフォルダが今あるかは組み立てながら分かる)。
            var liveFolders = new HashSet<FolderRef>();
            List<AbstractSceneOutlinerTreeItem> visibleRoots = BuildScopeContents(FolderScope.Of(level), filter, liveFolders);
            SyncList(_levelNode.Children, visibleRoots, _levelNode);
            foreach (FolderRef stale in _folderNodes.Keys.Where(key => !liveFolders.Contains(key)).ToList())
            {
                _revealedExpansion.Remove(_folderNodes[stale]);
                _folderNodes.Remove(stale);
            }

            // フィルタ時は一致が配下に無ければレベルごと隠す。無フィルタなら常に表示。
            bool levelVisible = filter == null || visibleRoots.Count > 0;
            SyncList(_rootItems, levelVisible ? new List<AbstractSceneOutlinerTreeItem> { _levelNode } : EmptyItems, null);

            OnPropertyChanged(nameof(IsEmpty));
            OnPropertyChanged(nameof(CanCreateFolder));
        }

        private static readonly List<AbstractSceneOutlinerTreeItem> EmptyItems = new();

        // 同じ親の下のフォルダは名前順(大文字小文字を区別しない。同名違いは ordinal で安定させる)。
        private static int CompareFolderNames(string a, string b)
        {
            int byName = StringComparer.OrdinalIgnoreCase.Compare(EntityFolderPath.Leaf(a), EntityFolderPath.Leaf(b));
            return byName != 0 ? byName : StringComparer.Ordinal.Compare(a, b);
        }

        // Populate 1 回分・持ち主 1 つぶんのフォルダ配置(パス → 直下のフォルダ / 直下のエンティティ)。
        private sealed class FolderLayout
        {
            public FolderLayout(EntityId owner, HashSet<FolderRef> liveFolders)
            {
                Owner = owner;
                LiveFolders = liveFolders;
            }

            public EntityId Owner { get; }
            public HashSet<FolderRef> LiveFolders { get; }

            public Dictionary<string, List<string>> Subfolders { get; } = new(StringComparer.Ordinal);
            public Dictionary<string, List<Entity>> Entities { get; } = new(StringComparer.Ordinal);

            public List<string> SubfoldersOf(string path) =>
                Subfolders.TryGetValue(path, out List<string>? list) ? list : Subfolders[path] = new List<string>();

            public List<Entity> EntitiesOf(string path) =>
                Entities.TryGetValue(path, out List<Entity>? list) ? list : Entities[path] = new List<Entity>();
        }

        // 持ち主 1 つぶんの直下の行(フォルダ → フォルダに入っていないエンティティ)。レベルもエンティティも同じ組み立て。
        private List<AbstractSceneOutlinerTreeItem> BuildScopeContents(FolderScope scope, string? filter, HashSet<FolderRef> liveFolders)
        {
            SortedSet<string> folders = EntityFolders.All(scope);
            var layout = new FolderLayout(scope.Owner, liveFolders);
            foreach (string folder in folders)
            {
                liveFolders.Add(new FolderRef(scope.Owner, folder));
                layout.SubfoldersOf(EntityFolderPath.Parent(folder)).Add(folder);
            }
            foreach (List<string> siblings in layout.Subfolders.Values)
            {
                siblings.Sort(CompareFolderNames);
            }
            foreach (Entity entity in scope.Members)
            {
                layout.EntitiesOf(entity.FolderPath).Add(entity);
            }
            return BuildFolderContents(string.Empty, layout, filter);
        }

        // フォルダ path の直下に出す行 = サブフォルダ(名前順)→ エンティティ(持ち主の子の並び順)。
        private List<AbstractSceneOutlinerTreeItem> BuildFolderContents(string path, FolderLayout layout, string? filter)
        {
            var visible = new List<AbstractSceneOutlinerTreeItem>();
            if (layout.Subfolders.TryGetValue(path, out List<string>? subfolders))
            {
                foreach (string subfolder in subfolders)
                {
                    if (BuildFolder(subfolder, layout, filter) is { } folderNode)
                    {
                        visible.Add(folderNode);
                    }
                }
            }
            if (layout.Entities.TryGetValue(path, out List<Entity>? entities))
            {
                foreach (Entity entity in entities)
                {
                    if (BuildVisible(entity, filter, layout.LiveFolders) is { } node)
                    {
                        visible.Add(node);
                    }
                }
            }
            return visible;
        }

        // フォルダの据え置きノードを返し、可視な中身を増分同期する(フィルタの規則は BuildVisible と同じ)。
        private FolderTreeItem? BuildFolder(string path, FolderLayout layout, string? filter)
        {
            FolderTreeItem node = GetOrCreateFolderNode(layout.Owner, path);
            bool selfMatch = filter == null || EntityFolderPath.Leaf(path).Contains(filter, StringComparison.OrdinalIgnoreCase);
            List<AbstractSceneOutlinerTreeItem> contents = BuildFolderContents(path, layout, filter);
            if (filter != null && !selfMatch && contents.Count == 0)
            {
                return null;
            }
            SyncList(node.Children, contents, node);
            if (filter != null && contents.Count > 0 && !node.IsExpanded)
            {
                _revealedExpansion.TryAdd(node, node.IsExpanded);
                node.IsExpanded = true;
            }
            return node;
        }

        private FolderTreeItem GetOrCreateFolderNode(EntityId owner, string path)
        {
            var key = new FolderRef(owner, path);
            if (!_folderNodes.TryGetValue(key, out FolderTreeItem? node))
            {
                node = new FolderTreeItem(this, owner, path) { IsExpanded = true };
                _folderNodes[key] = node;
            }
            return node;
        }

        // entity に対応する据え置きノードを返し、可視な子を増分同期する。フィルタ時に「自身も子孫も不一致」なら null。
        private EntityTreeItemViewModel? BuildVisible(Entity entity, string? filter, HashSet<FolderRef> liveFolders)
        {
            EntityTreeItemViewModel node = GetOrCreateNode(entity);
            bool selfMatch = filter == null || entity.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);

            // 子はこのエンティティのフォルダでまとめる(フォルダ → フォルダに入っていない子)。
            List<AbstractSceneOutlinerTreeItem> visibleChildren = BuildScopeContents(FolderScope.Of(entity), filter, liveFolders);

            if (filter != null && !selfMatch && visibleChildren.Count == 0)
            {
                return null; // 自身も子孫も不一致 → 隠す
            }

            SyncList(node.Children, visibleChildren, node);

            // 子孫一致を見せるため一時展開する。元の状態は一度だけ保存し、フィルタ解除時に戻す。
            if (filter != null && visibleChildren.Count > 0 && !node.IsExpanded)
            {
                _revealedExpansion.TryAdd(node, node.IsExpanded);
                node.IsExpanded = true;
            }
            return node;
        }

        private EntityTreeItemViewModel GetOrCreateNode(Entity entity)
        {
            if (!_entityNodes.TryGetValue(entity.Id, out EntityTreeItemViewModel? node))
            {
                // 新規ノードは既定で展開(初出のみ)。以降はノードが展開状態を保持する。
                node = new EntityTreeItemViewModel(entity, _dataSource, _visibility)
                {
                    IsExpanded = entity.Children.Count > 0,
                    ToggleVisibilityInterceptor = ToggleVisibilityForSelection,
                };
                _entityNodes[entity.Id] = node;
            }
            return node;
        }

        // target を desired に最小操作で一致させる(据え置きノードを使い回し、不要な Reset を出さない)。
        // parent != null のとき、挿入した子の親リンクも更新する。
        private static void SyncList(
            ObservableCollection<AbstractSceneOutlinerTreeItem> target,
            List<AbstractSceneOutlinerTreeItem> desired,
            AbstractSceneOutlinerTreeItem? parent)
        {
            var desiredSet = new HashSet<AbstractSceneOutlinerTreeItem>(desired);
            for (int i = target.Count - 1; i >= 0; i--)
            {
                if (!desiredSet.Contains(target[i]))
                {
                    // 別の親(フォルダ行等)へ移った行は、そちらの同期で親リンクが付け替わっている = 消さない
                    // (行の持ち主判定 OwnerOf は親リンクを辿る)。
                    if (ReferenceEquals(target[i].Parent, parent))
                    {
                        target[i].SetParent(null);
                    }
                    target.RemoveAt(i);
                }
            }
            for (int i = 0; i < desired.Count; i++)
            {
                AbstractSceneOutlinerTreeItem want = desired[i];
                int cur = target.IndexOf(want);
                if (cur < 0)
                {
                    target.Insert(i, want);
                    want.SetParent(parent);
                }
                else if (cur != i)
                {
                    target.Move(cur, i);
                }
            }
        }

        /// <summary>
        /// 行のアクティベート(ダブルクリック)。
        ///  1. F キーと同じ <see cref="ActivateFrameCommandId"/>(選択をビューポートに収める)を起動する。
        ///     ダブルクリックの 1 打目で行は選択済み=モデル選択もその行なので、ランタイム側は現在の選択を収める。
        ///  2. entity を publish する(意味は購読側。Prefab インスタンスならエディタを開く等)。
        /// </summary>
        public void ActivateItem(AbstractSceneOutlinerTreeItem? item)
        {
            if (item is FolderTreeItem folder)
            {
                folder.IsExpanded = !folder.IsExpanded; // フォルダはビューポートに対応物が無い = 開閉だけ
                return;
            }
            if (item is not EntityTreeItemViewModel entityItem)
            {
                return;
            }
            _commands?.TryInvoke(ActivateFrameCommandId, new CommandContext { Source = this, Selection = GetSelectedItems() });
            _activation?.Publish(entityItem.Entity);
        }

        /// <summary>
        /// 目アイコンの横取り(<see cref="EntityTreeItemViewModel.ToggleVisibilityInterceptor"/>)。
        /// クリックした行が複数選択の一部なら、その行の「新しい状態」を選択中の全エンティティへ一括適用する
        /// (選択 A/B/C で A の目を閉じると B/C も閉じる。開く場合も同じ)。
        /// 選択外の行や単独選択は従来どおり自行だけ(false を返して行 VM に任せる)。
        /// </summary>
        private bool ToggleVisibilityForSelection(EntityTreeItemViewModel item)
        {
            if (_visibility == null || SelectedItems.Count <= 1 || !SelectedItems.Contains(item))
            {
                return false;
            }
            bool hidden = !item.IsEditorHidden;
            _visibility.SetEditorHidden(SelectedEntityIds(), hidden);
            return true;
        }

        /// <summary>右クリックメニュー構築時に選択中アイテムを供給する。</summary>
        public IReadOnlyList<object> GetSelectedItems() => SelectedItems.Cast<object>().ToList();

        /// <summary>全ノードを選択する(Ctrl+A)。</summary>
        public void SelectAll()
        {
            if (Source.RowSelection is not { } rowSelection)
            {
                return;
            }
            // バッチで括らないと Select 1 回ごとに SelectionChanged → OnRowSelectionChanged が走り、
            // 毎回 SelectedItems を全件再構築して O(N^2)(= 全選択が激重)になる。End で 1 回に集約する。
            rowSelection.BeginBatchUpdate();
            try
            {
                foreach ((AbstractSceneOutlinerTreeItem _, IndexPath path) in EnumerateWithPath(_rootItems, default, true))
                {
                    rowSelection.Select(path);
                }
            }
            finally
            {
                rowSelection.EndBatchUpdate();
            }
        }

        /// <summary>単一選択時のみインラインリネームを開始できる。</summary>
        public bool CanRenameSelected => SelectedItems.Count == 1;

        /// <summary>
        /// 選択中の単一アイテムのインラインリネームを開始する。
        /// 右クリック「Rename」と F2 ショートカットの共通実体(どちらも Outliner.Rename コマンド経由)。
        /// </summary>
        public void BeginRenameSelected()
        {
            if (SelectedItems.Count == 1)
            {
                SelectedItems[0].BeginRename();
            }
        }

        /// <summary>選択中のエンティティをシーンから削除する(右クリック「Delete」と Delete キーの共通実体)。</summary>
        /// <remarks>
        /// フォルダは**中身ごと**消す(中のエンティティも・サブフォルダの中も)。中身を残してフォルダだけを外すのは
        /// <see cref="DissolveSelectedFolders"/>。エンティティとフォルダを両方選んでいれば 1 つの Undo にまとめる。
        /// </remarks>
        public void DeleteSelected()
        {
            List<Entity> entities = SelectedItems
                .OfType<EntityTreeItemViewModel>()
                .Select(item => item.Entity)
                .ToList();
            List<FolderRef> folders = SelectedItems.OfType<FolderTreeItem>().Select(folder => folder.Ref).ToList();
            if (folders.Count > 0)
            {
                _dataSource.DeleteFolders(folders, entities);
            }
            else if (entities.Count > 0)
            {
                _dataSource.DeleteEntities(entities);
            }
        }

        /// <summary>フォルダを解除できるか(フォルダ行を選んでいる)。</summary>
        public bool CanDissolveSelectedFolders => _dataSource.CanEditFolders && SelectedItems.OfType<FolderTreeItem>().Any();

        /// <summary>選択中のフォルダを解除する(フォルダだけを外し、中身は 1 つ上へ出す。エンティティは消さない)。</summary>
        public void DissolveSelectedFolders()
        {
            List<FolderRef> folders = SelectedItems.OfType<FolderTreeItem>().Select(folder => folder.Ref).ToList();
            if (folders.Count > 0)
            {
                _dataSource.DissolveFolders(folders);
            }
        }

        // ===== フォルダ(Docs/Design/OutlinerFolders.md)=====

        /// <summary>フォルダを作れるか(ドキュメントが開いている)。</summary>
        public bool CanCreateFolder => _dataSource.CanEditFolders && _dataSource.Level != null;

        /// <summary>
        /// 新しいフォルダを作って名前の入力を始める(右クリック「New Folder」/ 検索欄横のボタン)。置き場所(Docs/Design/OutlinerFolders.md §4):
        /// <list type="number">
        /// <item>フォルダを選んでいればその中(同じ持ち主)</item>
        /// <item>エンティティを選んでいて全部が同じ親の子なら、その親の中(共通のフォルダの中)に作り、選んだものを入れる</item>
        /// <item>それ以外はレベルのルート(選んだもののうちルートのエンティティを入れる)</item>
        /// </list>
        /// 子エンティティをフォルダへ入れても transform の親子は変わらない。
        /// </summary>
        [CommunityToolkit.Mvvm.Input.RelayCommand]
        public void CreateFolder()
        {
            if (!CanCreateFolder || _dataSource.Level is null)
            {
                return;
            }
            List<EntityTreeItemViewModel> picked = SelectedItems.OfType<EntityTreeItemViewModel>().ToList();
            EntityId owner;
            string parent;
            List<Entity> moveIn;
            if (SelectedItems.OfType<FolderTreeItem>().FirstOrDefault() is { } selectedFolder)
            {
                owner = selectedFolder.FolderOwner;
                parent = selectedFolder.Path;
                moveIn = picked.Where(item => OwnerOf(item) == owner).Select(item => item.Entity).ToList();
            }
            else if (picked.Count > 0 && picked.Select(OwnerOf).Distinct().Count() == 1)
            {
                owner = OwnerOf(picked[0]);
                List<string> homes = picked.Select(item => item.Entity.FolderPath).Distinct().ToList();
                parent = homes.Count == 1 ? homes[0] : string.Empty;
                moveIn = picked.Select(item => item.Entity).ToList();
            }
            else
            {
                owner = EntityId.None;
                parent = string.Empty;
                moveIn = picked.Where(item => OwnerOf(item) == EntityId.None).Select(item => item.Entity).ToList();
            }
            BeginNewFolder(owner, parent, moveIn);
        }

        /// <summary>エンティティ行 1 つを選んでいれば、その中(子を整理するフォルダ)に空のフォルダを作れる。</summary>
        public bool CanCreateFolderInside => CanCreateFolder
            && SelectedItems.Count == 1 && SelectedItems[0] is EntityTreeItemViewModel;

        /// <summary>選択中のエンティティの中に空のフォルダを作って名前の入力を始める(右クリック「New Folder Inside」)。</summary>
        public void CreateFolderInside()
        {
            if (CanCreateFolderInside && SelectedItems[0] is EntityTreeItemViewModel item)
            {
                item.IsExpanded = true;
                BeginNewFolder(item.Entity.Id, string.Empty, Array.Empty<Entity>());
            }
        }

        private void BeginNewFolder(EntityId owner, string parent, IReadOnlyList<Entity> moveIn)
        {
            if (ScopeOf(owner) is not { } scope)
            {
                return;
            }
            string path = EntityFolders.UniqueChildPath(scope, parent);
            _pendingFolderRename = new FolderRef(owner, path);
            // 選択の解除も同じ Undo に入れる(別エントリだと Ctrl+Z 1 回目が選択だけを戻す)。新しい行は反映時に選ぶ。
            using (_dataSource.BeginEdit("New Folder"))
            {
                _selection?.SetSelection(Array.Empty<object>(), source: null);
                _dataSource.CreateFolder(owner, path, moveIn);
            }
        }

        // 行の持ち主(フォルダを挟んでも transform の親)= 祖先の最初のエンティティ行。レベル直下なら None。
        private static EntityId OwnerOf(AbstractSceneOutlinerTreeItem item)
        {
            for (AbstractSceneOutlinerTreeItem? parent = item.Parent; parent != null; parent = parent.Parent)
            {
                if (parent is EntityTreeItemViewModel entityParent)
                {
                    return entityParent.Entity.Id;
                }
            }
            return EntityId.None;
        }

        // 持ち主のフォルダの空間(None = レベルのルート)。持ち主の行がもう無ければ null。
        private FolderScope? ScopeOf(EntityId owner)
        {
            if (!owner.IsValid)
            {
                return _dataSource.Level is { } level ? FolderScope.Of(level) : null;
            }
            return _entityNodes.TryGetValue(owner, out EntityTreeItemViewModel? node) ? FolderScope.Of(node.Entity) : null;
        }

        /// <summary>フォルダ行の改名(インライン編集の確定)。区切り文字は '_' に置き換える。</summary>
        internal void RenameFolder(FolderTreeItem folder, string newName)
        {
            string leaf = EntityFolderPath.SanitizeLeaf(newName);
            if (leaf.Length > 0)
            {
                MoveFolder(folder, EntityFolderPath.Combine(EntityFolderPath.Parent(folder.Path), leaf));
            }
        }

        private void MoveFolder(FolderTreeItem folder, string newPath)
        {
            string oldPath = folder.Path;
            if (!_dataSource.CanEditFolders || oldPath == newPath || EntityFolderPath.IsSameOrUnder(newPath, oldPath))
            {
                return;
            }
            RekeyFolders(folder.FolderOwner, oldPath, newPath);
            _dataSource.MoveFolder(folder.FolderOwner, oldPath, newPath);
        }

        // 改名/移動の前に据え置きノードのキーを付け替える(展開状態と選択を保つ)。行き先に既存フォルダがあれば合流 =
        // 付け替えない(次の Populate で古いノードは捨てられる)。
        private void RekeyFolders(EntityId owner, string oldPath, string newPath)
        {
            List<FolderRef> moving = _folderNodes.Keys
                .Where(key => key.Owner == owner && EntityFolderPath.IsSameOrUnder(key.Path, oldPath)).ToList();
            List<FolderRef> targets = moving.Select(key => key with { Path = EntityFolderPath.Rebase(key.Path, oldPath, newPath) }).ToList();
            if (targets.Any(target => _folderNodes.ContainsKey(target) && !moving.Contains(target)))
            {
                return;
            }
            List<FolderTreeItem> nodes = moving.Select(key => _folderNodes[key]).ToList();
            foreach (FolderRef key in moving)
            {
                _folderNodes.Remove(key);
            }
            for (int i = 0; i < nodes.Count; i++)
            {
                nodes[i].Path = targets[i].Path;
                _folderNodes[targets[i]] = nodes[i];
            }
        }

        // フォルダ配下(サブフォルダ含む)に入っている、持ち主の直下のエンティティ。
        private IEnumerable<Entity> RootsInFolder(FolderTreeItem folder) =>
            ScopeOf(folder.FolderOwner) is { } scope ? EntityFolders.MembersUnder(scope, folder.Path) : Enumerable.Empty<Entity>();

        /// <summary>選択中のエンティティ + 選択中のフォルダの中身(ルート)。可視性の一括操作の対象。</summary>
        private List<EntityId> SelectedEntityIds()
        {
            var ids = new List<EntityId>();
            var seen = new HashSet<EntityId>();
            foreach (AbstractSceneOutlinerTreeItem item in SelectedItems)
            {
                IEnumerable<Entity> entities = item switch
                {
                    EntityTreeItemViewModel entityItem => new[] { entityItem.Entity },
                    FolderTreeItem folder => RootsInFolder(folder),
                    _ => Enumerable.Empty<Entity>(),
                };
                foreach (Entity entity in entities)
                {
                    if (seen.Add(entity.Id))
                    {
                        ids.Add(entity.Id);
                    }
                }
            }
            return ids;
        }

        /// <summary>フォルダの目アイコンの表示: 中身のルートが 1 つ以上あり、全部隠れている(集計)。</summary>
        internal bool IsFolderHidden(FolderTreeItem folder)
        {
            bool any = false;
            foreach (Entity root in RootsInFolder(folder))
            {
                any = true;
                bool visible = _visibility != null ? _visibility.IsVisibleInHierarchy(root) : root.Visible;
                if (visible)
                {
                    return false;
                }
            }
            return any;
        }

        /// <summary>
        /// フォルダの目アイコン: 中身のルートの一時非表示をまとめて切り替える(フォルダ自身は状態を持たない)。
        /// そのフォルダが複数選択の一部なら、選択全体(エンティティ + フォルダの中身)へ同じ状態を適用する。
        /// </summary>
        internal void ToggleFolderVisibility(FolderTreeItem folder)
        {
            if (_visibility == null)
            {
                return;
            }
            bool hide = !IsFolderHidden(folder);
            List<EntityId> ids = SelectedItems.Count > 1 && SelectedItems.Contains(folder)
                ? SelectedEntityIds()
                : RootsInFolder(folder).Select(entity => entity.Id).ToList();
            if (ids.Count > 0)
            {
                _visibility.SetEditorHidden(ids, hide);
            }
        }

        private void RefreshFolderVisibility()
        {
            foreach (FolderTreeItem folder in _folderNodes.Values)
            {
                folder.RefreshVisibility();
            }
        }

        // ===== 可視性(目アイコン=一時非表示。Docs/Design/EntityVisibility.md §5-2)=====

        /// <summary>目アイコン操作が可能か(サービス接続済み)。</summary>
        public bool CanChangeVisibility => _visibility != null;

        /// <summary>選択エンティティを一時的に隠す(H)。</summary>
        public void HideSelected()
        {
            if (_visibility == null)
            {
                return;
            }
            List<EntityId> ids = SelectedEntityIds();
            if (ids.Count > 0)
            {
                _visibility.SetEditorHidden(ids, true);
            }
        }

        /// <summary>全ての一時非表示を解除する(Ctrl+H)。永続フラグ(Visible=false)は触らない。</summary>
        public void ShowAll() => _visibility?.ShowAll();

        /// <summary>
        /// 選択だけを残して他を隠す(Isolate)。選択の祖先は(子を見せるため)隠さず、選択の子孫は
        /// 階層合成で見えたままになる。既存の一時非表示は置き換える。
        /// </summary>
        public void IsolateSelected()
        {
            if (_visibility == null || _dataSource.Level is not { } level)
            {
                return;
            }
            var keep = new HashSet<EntityId>(SelectedEntityIds());
            if (keep.Count == 0)
            {
                return;
            }
            var hide = new List<EntityId>();
            var show = new List<EntityId>();
            foreach (Entity root in level.Entities)
            {
                CollectIsolate(root, keep, insideKept: false, hide, show);
            }
            _visibility.SetEditorHidden(show, false);
            _visibility.SetEditorHidden(hide, true);
        }

        // 戻り値: サブツリーに keep を含むか。keep の祖先と keep 自身とその子孫は show、それ以外は hide。
        private static bool CollectIsolate(Entity entity, HashSet<EntityId> keep, bool insideKept, List<EntityId> hide, List<EntityId> show)
        {
            bool isKept = insideKept || keep.Contains(entity.Id);
            bool childHasKept = false;
            foreach (Entity child in entity.Children)
            {
                childHasKept |= CollectIsolate(child, keep, isKept, hide, show);
            }
            if (isKept || childHasKept)
            {
                show.Add(entity.Id);
            }
            else
            {
                hide.Add(entity.Id);
            }
            return isKept || childHasKept;
        }

        /// <summary>entity 以下のノードの可視性表示を再通知する(モデル階層で辿る=フィルタで隠れた行も含む)。</summary>
        private void RefreshVisibilitySubtree(Entity entity)
        {
            if (_entityNodes.TryGetValue(entity.Id, out EntityTreeItemViewModel? node))
            {
                node.RefreshVisibility();
            }
            foreach (Entity child in entity.Children)
            {
                RefreshVisibilitySubtree(child);
            }
        }

        // ===== ドラッグ&ドロップ（親子変更）。検証もコミットも Model 層経由。 =====

        /// <summary>dragged を target の位置(position)へ落としてよいか。UI 規則 + Model 検証。</summary>
        public bool CanDrop(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged,
            AbstractSceneOutlinerTreeItem? target,
            TreeDataGridRowDropPosition position)
        {
            if (target == null || position == TreeDataGridRowDropPosition.None || dragged.Count == 0)
            {
                return false;
            }

            AbstractSceneOutlinerTreeItem? newParentNode =
                position == TreeDataGridRowDropPosition.Inside ? target : target.Parent;
            if (newParentNode == null)
            {
                return false; // レベル行の前後(ツリーの外)
            }
            // 落とし先の持ち主(フォルダ行ならその持ち主、エンティティ行ならそのエンティティ、レベル行なら None)。
            EntityId destinationOwner = newParentNode switch
            {
                FolderTreeItem folderParent => folderParent.FolderOwner,
                EntityTreeItemViewModel entityParent => entityParent.Entity.Id,
                _ => EntityId.None,
            };
            if (newParentNode is FolderTreeItem && !_dataSource.CanEditFolders)
            {
                return false;
            }

            // 祖先も一緒にドラッグしている行は祖先ごと動く = 単独の移動としては検査しない(実行の DropIntoFolder と同じ集合)。
            List<AbstractSceneOutlinerTreeItem> movers = TopMostDragged(dragged);
            foreach (AbstractSceneOutlinerTreeItem item in dragged)
            {
                // 自分自身・自分の子孫へは落とせない（循環防止）。
                if (newParentNode == item || IsDescendantOf(newParentNode, item))
                {
                    return false;
                }
                if (position == TreeDataGridRowDropPosition.Inside && target == item)
                {
                    return false;
                }
                if (!movers.Contains(item))
                {
                    continue;
                }

                switch (item)
                {
                    case FolderTreeItem draggedFolder:
                        // フォルダは同じ持ち主の中だけ動かせる(持ち主を変えると中身の親子が変わる = 意図しない大きな変更)。
                        if (!_dataSource.CanEditFolders || draggedFolder.FolderOwner != destinationOwner)
                        {
                            return false;
                        }
                        break;

                    case EntityTreeItemViewModel dragVm:
                        // 落とし先の持ち主の子になる(持ち主 None = ルート)。
                        Entity? newParentEntity = destinationOwner.IsValid && _entityNodes.TryGetValue(destinationOwner, out EntityTreeItemViewModel? ownerNode)
                            ? ownerNode.Entity : null;
                        if (!_dataSource.CanReparent(dragVm.Entity, newParentEntity))
                        {
                            return false;
                        }
                        break;

                    default:
                        return false; // レベル行は移動対象外。
                }
            }

            return true;
        }

        /// <summary>dragged を移動する。Model 層へコミットしてからツリーを作り直す。</summary>
        public void PerformDrop(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged,
            AbstractSceneOutlinerTreeItem? target,
            TreeDataGridRowDropPosition position)
        {
            if (!CanDrop(dragged, target, position))
            {
                return;
            }

            // フォルダを扱えるなら、落とし先の持ち主 + フォルダ(フォルダ行の中 / 持ち主の直下 = フォルダ無し)へ移す。
            // 親の付け替え・並び位置・フォルダの付け替えを 1 Undo で(持ち主が変わるとフォルダは外れるので入れ直す)。
            AbstractSceneOutlinerTreeItem? newParentNode =
                position == TreeDataGridRowDropPosition.Inside ? target : target!.Parent;
            if (_dataSource.CanEditFolders)
            {
                (EntityId owner, string folder) = newParentNode switch
                {
                    FolderTreeItem folderParent => (folderParent.FolderOwner, folderParent.Path),
                    EntityTreeItemViewModel entityParent => (entityParent.Entity.Id, string.Empty),
                    _ => (EntityId.None, string.Empty),
                };
                DropIntoFolder(dragged, target!, position, owner, folder);
                Populate();
                return;
            }

            foreach (AbstractSceneOutlinerTreeItem item in dragged)
            {
                if (item is not EntityTreeItemViewModel dragVm)
                {
                    continue;
                }

                Entity? newParentEntity;
                int index;

                if (position == TreeDataGridRowDropPosition.Inside)
                {
                    newParentEntity = (target as EntityTreeItemViewModel)?.Entity;
                    index = newParentEntity?.Children.Count ?? int.MaxValue;
                }
                else
                {
                    AbstractSceneOutlinerTreeItem? parentNode = target!.Parent;
                    newParentEntity = (parentNode as EntityTreeItemViewModel)?.Entity;
                    IList<AbstractSceneOutlinerTreeItem> siblings =
                        (IList<AbstractSceneOutlinerTreeItem>?)parentNode?.Children ?? _rootItems;
                    int targetIndex = siblings.IndexOf(target);
                    index = targetIndex + (position == TreeDataGridRowDropPosition.After ? 1 : 0);
                }

                _dataSource.Reparent(dragVm.Entity, newParentEntity, index);
            }

            // Model が単一の真実。コミット後に再構築して表示を同期する。
            Populate();
        }

        // 持ち主 owner(None = ルート)のフォルダ folder(空 = フォルダ無し)へ落とす。フォルダは移動(配下ごと。同じ持ち主の中)、
        // エンティティは持ち主の子にしてフォルダを付け替える。1 回のドロップ = 1 Undo。ドラッグ対象の祖先も一緒にドラッグして
        // いれば、祖先の移動に任せる(二重に動かさない)。
        private void DropIntoFolder(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged,
            AbstractSceneOutlinerTreeItem target,
            TreeDataGridRowDropPosition position,
            EntityId owner,
            string folder)
        {
            List<AbstractSceneOutlinerTreeItem> movers = TopMostDragged(dragged);

            // 持ち主の子の並び位置: 持ち主の直下のエンティティ行の前後に落としたときだけ意味がある(フォルダは名前順)。
            int index = -1;
            if (position != TreeDataGridRowDropPosition.Inside && target is EntityTreeItemViewModel targetEntity
                && ScopeOf(owner) is { } scope && scope.Members.ToList().IndexOf(targetEntity.Entity) is int targetIndex and >= 0)
            {
                index = targetIndex + (position == TreeDataGridRowDropPosition.After ? 1 : 0);
            }

            using (_dataSource.BeginEdit("Move to Folder"))
            {
                foreach (FolderTreeItem moved in movers.OfType<FolderTreeItem>())
                {
                    MoveFolder(moved, EntityFolderPath.Combine(folder, EntityFolderPath.Leaf(moved.Path)));
                }
                List<Entity> entities = movers.OfType<EntityTreeItemViewModel>().Select(item => item.Entity).ToList();
                if (entities.Count > 0)
                {
                    _dataSource.MoveToFolder(entities, owner, folder, index);
                }
            }
        }

        // ドラッグ対象のうち、祖先が一緒にドラッグされていないもの(= 自分で動くもの)。
        private static List<AbstractSceneOutlinerTreeItem> TopMostDragged(IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged) =>
            dragged.Where(item => !dragged.Any(other => other != item && IsDescendantOf(item, other))).ToList();

        private static bool IsDescendantOf(AbstractSceneOutlinerTreeItem? node, AbstractSceneOutlinerTreeItem ancestor)
        {
            for (AbstractSceneOutlinerTreeItem? n = node; n != null; n = n.Parent)
            {
                if (n == ancestor)
                {
                    return true;
                }
            }
            return false;
        }

        private void OnRowSelectionChanged(
            object? sender, TreeSelectionModelSelectionChangedEventArgs<AbstractSceneOutlinerTreeItem> e)
        {
            // SelectedItems を Clear+Add で作り直すと各ミューテーションで CollectionChanged が
            // 飛ぶため、ここでは publish せず、作り直し後に最終状態を 1 回だけ publish する
            // (中間の空状態が選択 Undo に積まれるのを防ぐ)。
            SelectedItems.Clear();
            if (Source.RowSelection is { } rowSelection)
            {
                foreach (AbstractSceneOutlinerTreeItem? item in rowSelection.SelectedItems)
                {
                    if (item != null)
                    {
                        SelectedItems.Add(item);
                    }
                }
            }
            PublishSelection();
        }

        private bool _applyingModelSelection;

        /// <summary>現在の選択を Model 層(データ源 + 選択サービス)へ 1 回だけ反映する。</summary>
        private void PublishSelection()
        {
            List<Entity> items = SelectedItems.OfType<EntityTreeItemViewModel>().Select(x => x.Entity).ToList();
            // モデル層へ選択を publish(source=this。自分が起こした変更は購読側で無視される)。
            // モデル選択を写している最中(他ペイン/ピッキング起点)は、こちらから書き戻さない(複数ペインで多重発火しない)。
            if (!_applyingModelSelection)
            {
                _dataSource.SetSelectedEntities(items);
                // エンティティそのものを publish(コンポーネント階層パネル/Details がこれに反応する)。
                _selection?.SetSelection(items, source: this);
            }
        }

        /// <summary>外部要因の選択変更で、最初の選択行を表示領域へスクロールさせる通知(行 index)。View が購読する。</summary>
        public event Action<int>? ScrollToRowRequested;

        /// <summary>モデル層の選択変更(外部要因)を TreeDataGrid の行選択へ反映する。</summary>
        private void OnModelSelectionChanged(object? source) => OnModelSelectionChanged(source, null);

        /// <param name="keepFolders">
        /// モデル選択に載らない行(フォルダ)で、引き直した後も選んだままにするもの。構造変更の反映(ApplyEdit)が渡す。
        /// 外部要因の選択変更では null(= フォルダ行の選択は外れる)。
        /// </param>
        private void OnModelSelectionChanged(object? source, IReadOnlyList<FolderTreeItem>? keepFolders)
        {
            if (ReferenceEquals(source, this) || _selection == null)
            {
                return; // 自分が起こした変更は無視(ループ防止)。
            }
            if (Source.RowSelection is not { } rowSelection)
            {
                return;
            }

            var payloads = new HashSet<object>(_selection.Selection);
            IndexPath firstPath = default;
            bool haveFirst = false;
            _applyingModelSelection = true;
            rowSelection.BeginBatchUpdate(); // 多数選択時の SelectionChanged 連発(O(N^2))を 1 回に集約。
            try
            {
                rowSelection.Clear();
                foreach ((AbstractSceneOutlinerTreeItem node, IndexPath path) in EnumerateWithPath(_rootItems, default, true))
                {
                    if ((node is EntityTreeItemViewModel e && payloads.Contains(e.Entity))
                        || (node is FolderTreeItem f && keepFolders?.Contains(f) == true))
                    {
                        rowSelection.Select(path);
                        if (!haveFirst)
                        {
                            firstPath = path;
                            haveFirst = true;
                        }
                    }
                }
            }
            finally
            {
                rowSelection.EndBatchUpdate();
                _applyingModelSelection = false;
            }

            // 外部選択(ランタイムのピッキング等)で選ばれた行を可視化: 祖先を展開してからスクロールを要求する。
            if (haveFirst)
            {
                IndexPath prefix = default;
                for (int depth = 0; depth < firstPath.Count - 1; depth++)
                {
                    prefix = prefix.Append(firstPath[depth]);
                    Source.Expand(prefix); // 折りたたまれた親の下でも行が見えるようにする
                }
                int rowIndex = Source.Rows.ModelIndexToRowIndex(firstPath);
                if (rowIndex >= 0)
                {
                    ScrollToRowRequested?.Invoke(rowIndex);
                }
            }
        }

        /// <summary>各ノードとその TreeDataGrid 上の IndexPath を列挙する。</summary>
        private static IEnumerable<(AbstractSceneOutlinerTreeItem node, IndexPath path)> EnumerateWithPath(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> nodes, IndexPath prefix, bool isRoot)
        {
            for (int i = 0; i < nodes.Count; i++)
            {
                IndexPath path = isRoot ? new IndexPath(i) : prefix.Append(i);
                yield return (nodes[i], path);
                foreach (var c in EnumerateWithPath(nodes[i].Children, path, false))
                {
                    yield return c;
                }
            }
        }
    }
}
