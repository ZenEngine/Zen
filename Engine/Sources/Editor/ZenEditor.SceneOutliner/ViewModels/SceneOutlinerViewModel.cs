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
            EntityId parent = (target as EntityTreeItemViewModel)?.Entity.Id ?? EntityId.None;
            var spawned = new System.Collections.Generic.List<object>();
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
                _revealedExpansion.Clear();
                _levelNode = null;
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
                        break; // エンティティツリーには影響しない(コンポーネント階層パネルが更新する)。

                    case SceneChangeKind.VisibilityChanged:
                        // 永続フラグの変更(Details / Undo)。子孫の合成値も変わるのでサブツリーを再通知する。
                        if (_entityNodes.TryGetValue(change.Entity, out EntityTreeItemViewModel? visibilityNode))
                        {
                            RefreshVisibilitySubtree(visibilityNode.Entity);
                        }
                        break;

                    default: // Created / Reparented
                        structural = true;
                        break;
                }
            }

            if (structural)
            {
                Populate(); // キャッシュ非クリア → ノード据え置き(展開状態保持)、構造だけ最小差分で同期

                // モデル選択を行へ再適用する。選択サービス(同期)とツリー反映(Post)の順序は保証されない —
                // D&D 配置のように「生成 → 即選択 publish」だと、publish 時点では新エンティティの行が
                // まだ無く突き合わせが空振りする。行が揃った今、真実(モデル選択)から引き直す。
                OnModelSelectionChanged(source: null);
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
                return;
            }

            _levelNode ??= new LevelTreeItemViewModel(level) { IsExpanded = true };

            var visibleRoots = new List<AbstractSceneOutlinerTreeItem>();
            foreach (Entity entity in level.Entities)
            {
                if (BuildVisible(entity, filter) is { } node)
                {
                    visibleRoots.Add(node);
                }
            }
            SyncList(_levelNode.Children, visibleRoots, _levelNode);

            // フィルタ時は一致が配下に無ければレベルごと隠す。無フィルタなら常に表示。
            bool levelVisible = filter == null || visibleRoots.Count > 0;
            SyncList(_rootItems, levelVisible ? new List<AbstractSceneOutlinerTreeItem> { _levelNode } : EmptyItems, null);

            OnPropertyChanged(nameof(IsEmpty));
        }

        private static readonly List<AbstractSceneOutlinerTreeItem> EmptyItems = new();

        // entity に対応する据え置きノードを返し、可視な子を増分同期する。フィルタ時に「自身も子孫も不一致」なら null。
        private EntityTreeItemViewModel? BuildVisible(Entity entity, string? filter)
        {
            EntityTreeItemViewModel node = GetOrCreateNode(entity);
            bool selfMatch = filter == null || entity.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);

            var visibleChildren = new List<AbstractSceneOutlinerTreeItem>();
            foreach (Entity child in entity.Children)
            {
                if (BuildVisible(child, filter) is { } childNode)
                {
                    visibleChildren.Add(childNode);
                }
            }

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
                    target[i].SetParent(null);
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
            List<EntityId> ids = SelectedItems.OfType<EntityTreeItemViewModel>().Select(selected => selected.Entity.Id).ToList();
            _visibility.SetEditorHidden(ids, hidden);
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
        public void DeleteSelected()
        {
            List<Entity> entities = SelectedItems
                .OfType<EntityTreeItemViewModel>()
                .Select(item => item.Entity)
                .ToList();
            if (entities.Count > 0)
            {
                _dataSource.DeleteEntities(entities);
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
            List<EntityId> ids = SelectedItems.OfType<EntityTreeItemViewModel>().Select(item => item.Entity.Id).ToList();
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
            var keep = new HashSet<EntityId>(SelectedItems.OfType<EntityTreeItemViewModel>().Select(item => item.Entity.Id));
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

            foreach (AbstractSceneOutlinerTreeItem item in dragged)
            {
                if (item is not EntityTreeItemViewModel dragVm)
                {
                    return false; // エンティティ以外(レベル行)は移動対象外。
                }

                AbstractSceneOutlinerTreeItem? newParentNode =
                    position == TreeDataGridRowDropPosition.Inside ? target : target.Parent;

                // 自分自身・自分の子孫へは落とせない（循環防止）。
                if (newParentNode == item || IsDescendantOf(newParentNode, item))
                {
                    return false;
                }
                if (position == TreeDataGridRowDropPosition.Inside && target == item)
                {
                    return false;
                }

                // 親がレベル行(Entity 非保持)なら null=ルート扱い。
                Entity? newParentEntity = (newParentNode as EntityTreeItemViewModel)?.Entity;
                if (!_dataSource.CanReparent(dragVm.Entity, newParentEntity))
                {
                    return false;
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
        private void OnModelSelectionChanged(object? source)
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
                    if (node is EntityTreeItemViewModel e && payloads.Contains(e.Entity))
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
