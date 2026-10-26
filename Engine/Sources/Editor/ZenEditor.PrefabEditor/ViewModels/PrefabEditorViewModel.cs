using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.PrefabEditor.Integration;
using ZenEditor.Primitives;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.ViewModels
{
    /// <summary>
    /// Prefab 1 枚の編集セッション(Prefab Mode)。
    ///
    /// 編集は Core の <see cref="EntityDocument"/>(唯一の編集入口)を通す —— id 採番・索引・Undo・
    /// 変更通知はレベルと**同一の機構**。Prefab のためだけの編集経路は作らない。
    /// 窓は自分の <see cref="IUndoRedo"/> を持つ(本体シーンの履歴と混ざらない)。
    /// </summary>
    public sealed partial class PrefabEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly Prefab.PrefabAsset _asset;
        private readonly EntityFactory _entities;
        private readonly IAssetManager? _assets;
        private readonly IPropertyEditorRegistry _editors; // 必須(composition root が供給。野良 new 禁止)
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? _customizations;
        private readonly IClipboardService? _clipboard;
        private readonly ZenEditor.RuntimePreview.IPreviewCommands? _previewCommands; // ビューポート操作(ViewMode)の送信先

        public PrefabEditorViewModel(
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            IUndoRedo undo,
            IPropertyEditorRegistry editors,
            IAssetManager? assets = null,
            IClipboardService? clipboard = null,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations = null,
            Prefab.PrefabInstanceService? instances = null,
            IEnumerable<IEntityDocumentExtension>? extensions = null,
            Prefab.PrefabLevelExtension? prefabs = null,
            ILogService? log = null,
            IEntityActivationService? activation = null,
            IEntityDocumentRegistry? documents = null)
        {
            _instances = instances;
            _prefabs = prefabs;
            _log = log;
            _activation = activation;
            _documents = documents;
            _asset = asset;
            _entities = entities;
            _assets = assets;
            _editors = editors;
            _customizations = customizations;
            _clipboard = clipboard;
            _previewCommands = previewCommands;
            SelectedViewMode = ViewModes[0]; // ランタイムが Open ごとに Lit へリセットするため必ず先頭
            Undo = undo;

            // 永続 DTO → 実体モデル(+ 保存用スキーマの bind)。レベルと同じ経路。
            LevelPersistence.Hydrate(asset, entities);
            // 拡張(Prefab のネスト配置 = 拡張ブロブから派生個体を実体化)はレベルと同じ組で渡す。渡さないと
            // Prefab の中に置かれた Prefab はツリーにも出ず、編集も保存も伝播もされない。
            Document = new EntityDocument(asset, undo, extensions);
            _instances?.Track(Document); // ネストしている Prefab の更新をこの窓にも届ける
            _documents?.Register(Document); // 外からの操作(op)がこのタブの文書へ当てられるように(Detach で外す)
            Document.Changed += OnDocumentChanged;
            Document.DirtyChanged += OnDocumentDirtyChanged; // シェルフの Save 活性/● 表示
            // 配置済みインスタンスへのライブ反映。起点は履歴の Completed = **確定**の単位(単発の Set・ジェスチャの
            // 確定・構造変更・Undo/Redo・取り消し)で、ドラッグ途中の値では発火しない。詳細パネルの ValueChanged は
            // スクラブ中も毎回飛ぶので使わない(インスタンス数 × 再マージが毎フレーム走る)。
            Undo.Completed += OnEditCompleted;

            RebuildTree();
            Selected = Nodes.FirstOrDefault();

            // メニューバー(中央 IMenuService から構築)。登録変化(プラグイン後着等)で再構築。
            _rebuildMenuBar = () => Dispatcher.UIThread.Post(BuildMenuBar);
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed += _rebuildMenuBar;
            }
            BuildMenuBar();
        }

        // ===== ビューポート(埋め込みプレビューセッション)=====

        /// <summary>この窓のランタイムセッション ID(Launcher が OpenEmbedded の戻りで設定。IPC の宛先)。</summary>
        public ulong SessionId { get; set; }

        /// <summary>viewport ツールバーの表示モード(この窓の SessionId 付きで IPC 送信)。</summary>
        [ObservableProperty]
        public partial ZenEditor.RuntimePreview.PreviewViewMode SelectedViewMode { get; set; }

        public IReadOnlyList<ZenEditor.RuntimePreview.PreviewViewMode> ViewModes { get; } =
            ZenEditor.RuntimePreview.PreviewViewModes.Standard;

        partial void OnSelectedViewModeChanged(ZenEditor.RuntimePreview.PreviewViewMode value)
        {
            if (value != null && _previewCommands != null)
            {
                _ = _previewCommands.SetViewModeAsync(SessionId, value);
            }
        }

        // ===== タブ契約(IEditorTabDocument)。EditorTabWindow.Open(view, vm) が結線する =====

        /// <summary>タブ見出し(ランチャがアセット名から設定)。</summary>
        [ObservableProperty]
        public partial string TabTitle { get; set; } = "Prefab";

        System.Collections.IEnumerable? ZenEditor.UI.IEditorTabDocument.TabMenuItems => MenuBarItems;

        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }

        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        // ===== メニューバー(中央レジストリ駆動。MeshPreview と同型で View/タブは表示するだけ)=====

        private readonly Action _rebuildMenuBar;

        /// <summary>メニューバー項目(IMenuService の Build 結果。null = 本体未設定=非表示)。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<Control>? MenuBarItems { get; set; }

        private Action? _closeWindow;

        /// <summary>タブを閉じる手段(ランチャが結線)。「閉じる」メニューの実体。</summary>
        public Action? CloseWindow
        {
            get => _closeWindow;
            set
            {
                _closeWindow = value;
                BuildMenuBar(); // 閉じる可否が変わるので作り直す
            }
        }

        private void BuildMenuBar() =>
            MenuBarItems = TabMenuBar.Build(
                PrefabEditorMenuContribution.MenuId, new PrefabEditorCommandContext(this, CloseWindow));

        /// <summary>タブクローズ時のクリーンアップ(ランチャが結線)。購読を外してリークを防ぐ。</summary>
        public void Detach()
        {
            _detailsBinding?.Dispose();
            _detailsBinding = null;
            _details?.Dispose();
            _details = null;
            _instances?.Untrack(Document);
            _documents?.Unregister(Document);
            Document.Changed -= OnDocumentChanged;
            Document.DirtyChanged -= OnDocumentDirtyChanged;
            Undo.Completed -= OnEditCompleted;
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed -= _rebuildMenuBar;
            }
        }

        private readonly Prefab.PrefabInstanceService? _instances;
        private readonly Prefab.PrefabLevelExtension? _prefabs; // 窓ローカルの詳細パネルへ上書き表示を掛ける
        private readonly ILogService? _log; // 配置の拒否理由の可視化(ドロップ経路は無言になりがち)
        private readonly IEntityActivationService? _activation; // 行ダブルクリック → ネスト Prefab を開く(購読側が解決)
        private readonly IEntityDocumentRegistry? _documents; // 開いている文書の台帳(op がこのタブへ当てる窓口)

        private void OnEditCompleted(UndoCompletedEventArgs e)
        {
            if (e.AffectsContent)
            {
                _instances?.NotifyTemplateEdited(Document, Registry);
            }
        }

        public EntityDocument Document { get; }

        public IUndoRedo Undo { get; }

        public TypeRegistry Registry => _entities.Registry;

        public ObservableCollection<PrefabTreeNode> Nodes { get; } = new();

        [ObservableProperty]
        public partial PrefabTreeNode? Selected { get; set; }

        partial void OnSelectedChanged(PrefabTreeNode? value) => RebuildDetails();

        /// <summary>未保存編集があるか(シェルフの Save 活性と ● 表示。真実は Document)。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>編集対象アセットの id(シェルフの Browse = Show in Content Browser 用)。</summary>
        public AssetId AssetId => _asset.AssetId;

        private void OnDocumentDirtyChanged(bool dirty) => IsDirty = dirty;

        /// <summary>
        /// 値だけの変更(<see cref="SetComponentValuesChange"/> だけのバッチ = 詳細パネルの編集・その Undo)はツリーを作り直さず
        /// 詳細パネルの値を読み直す。作り直すと選択ノードが差し替わり、編集中の詳細パネルが破棄される(スクラブが途切れる)。
        /// 構造の変更が 1 つでも混じれば作り直す(本体の DetailPanelRefreshContribution と同じ規則。Docs/Design/SceneEditModel.md §3.4)。
        /// </summary>
        private void OnDocumentChanged(SceneChangeBatch batch)
        {
            if (batch.Changes.All(change => change is SetComponentValuesChange))
            {
                _details?.RefreshValues();
                return;
            }
            RebuildTree();
        }

        /// <summary>
        /// 選択行の詳細パネル(エンティティ行=そのエンティティ、コンポーネント行=属するエンティティ)。
        /// レベルと同じ**エンティティモード**(コンポーネント別グループ + 上部 Add Component)で表示する。
        /// 値の編集は document の編集入口で確定する(Undo・未保存マーク・上書きの記録が他の編集と同じ経路。SceneEditModel.md)。
        /// Prefab の上書き表示(元の値・変更マーク・Revert)は本体パネルと同じ <see cref="PrefabDetailBinding"/> を掛ける。
        /// **遅延構築**: DetailPanelViewModel は内部で Avalonia コントロール(編集子)を組むため、
        /// ヘッドレスの VM 単体テストが選択変更でプラットフォーム初期化に触れないよう、読取時に構築する。
        /// </summary>
        public DetailPanelViewModel? Details
        {
            get
            {
                if (!_detailsBuilt)
                {
                    _detailsBuilt = true;
                    _details = BuildDetails(Selected);
                }
                return _details;
            }
        }

        private DetailPanelViewModel? _details;
        private IDisposable? _detailsBinding;
        private bool _detailsBuilt;

        private void RebuildDetails()
        {
            // 旧パネルはレジストリ(OverlayApplied)等を購読しているので、捨てる前に必ず Dispose。
            _detailsBinding?.Dispose();
            _detailsBinding = null;
            _details?.Dispose();
            _details = null;
            _detailsBuilt = false;
            OnPropertyChanged(nameof(Details));
        }

        private DetailPanelViewModel? BuildDetails(PrefabTreeNode? node)
        {
            if (node?.Entity is not { } entity)
            {
                return null;
            }

            // 編集子(アセット参照ピッカー込み)は DetailPanel 共有の registry を使う — ここで new しない。
            // registry は ctor 必須引数(composition root の DI singleton)— フォールバック構築は
            // 「注入漏れで Show in Content Browser 等が静かに欠ける」事故になるので存在させない。

            var details = new DetailPanelViewModel(
                Undo,
                Registry,
                new SelectionService(), // 窓ローカル(本体の選択と混ざらない)
                _clipboard,
                factory: _entities,   // Add Component の候補列挙 + 生成
                document: Document,   // 追加/削除はこの窓の document 経由(id 採番/undo/dirty 一括)
                editors: _editors,
                customizations: _customizations)
            {
                // ツリーの削除(DeleteSelected)と同じ規則。
                CanRemoveComponent = static (_, component) => CanRemoveComponent(component),
            };
            if (node.Component is { } component)
            {
                entity.ActiveComponent = component; // コンポーネント行選択はそのグループを主役に
            }
            details.SetEntity(entity); // レベルと同じ: コンポーネント別グループ + 上部 Add Component
            if (_prefabs != null)
            {
                _detailsBinding = PrefabDetailBinding.Attach(details, _prefabs);
            }
            return details;
        }

        /// <summary>
        /// この窓で取り除けるコンポーネントか。ネスト Prefab 由来(派生)は構造を変えない(そのネスト Prefab を開いて編集)。
        /// ツリーの削除と詳細パネルの削除ボタン(<see cref="DetailPanelViewModel.CanRemoveComponent"/>)が同じこれを見る。
        /// </summary>
        public static bool CanRemoveComponent(ComponentInstance component) => component.DerivedFrom == null;

        /// <summary>選択エンティティの子として新しいエンティティを追加する(選択が無ければルート直下)。</summary>
        [RelayCommand]
        public void AddEntity()
        {
            EntityId parent = Selected?.Entity?.Id ?? EntityId.None;
            // レベルの作成メニュー・外からの操作と同じ組み立て(既定コンポーネント・id 採番・末尾へ挿入)。
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(Document, _entities, "Entity", Array.Empty<string>(), parent);
            if (plan.Entity is not { } entity)
            {
                return;
            }
            Document.ApplyLocalChanges(plan.Changes, "Create Entity");
            SelectEntity(entity.Id);
        }

        // ===== Prefab の配置(ネスト)。コンテンツブラウザからツリーへのドロップが入口 =====

        private static readonly AssetTypeId PrefabTypeId = AssetTypeId.Of(typeof(Prefab.PrefabAsset));

        /// <summary>ドラッグ中の可否(Prefab 型を 1 つ以上含み、自分自身ではない)。副作用なし。</summary>
        public bool CanPlacePrefabs(string? payload) =>
            _prefabs != null
            && AssetDragPayload.Decode(payload).Any(a => a.TypeId == PrefabTypeId && a.Id != AssetId);

        /// <summary>ドロップ確定。ペイロード中の Prefab を <paramref name="under"/> の下へ順に置く。1 つでも置けたら true。</summary>
        public bool PlacePrefabs(string? payload, Entity? under)
        {
            bool any = false;
            foreach ((AssetId id, AssetTypeId type) in AssetDragPayload.Decode(payload))
            {
                if (type == PrefabTypeId && PlacePrefab(id, under) != null)
                {
                    any = true;
                }
            }
            return any;
        }

        /// <summary>
        /// Prefab をこの Prefab の中へ配置する(= ネスト)。親は <paramref name="under"/> の**最寄りの永続エンティティ**
        /// (ネストの中の派生個体に直接ぶら下げる形は配置レコードが表せないので、その所有者側へ寄せる)。
        /// 無ければルート直下。配置は <see cref="Prefab.PrefabLevelExtension.Instantiate"/>(1 Undo)。
        /// 自分自身(直接/間接)を含む Prefab は置けない — 直接は事前に、間接は配置後の依存集合で検出して取り消す。
        /// 戻り値 = 生成したルート(選択もそこへ移す)。置けなければ null(理由は Output Log)。
        /// </summary>
        public Entity? PlacePrefab(AssetId prefab, Entity? under)
        {
            if (_prefabs == null)
            {
                Reject(prefab, "Prefab 拡張が注入されていない(ヘッドレス/未登録)");
                return null;
            }
            if (prefab == AssetId)
            {
                Reject(prefab, "自分自身は置けない");
                return null;
            }
            Entity? parent = PersistedAncestorOrSelf(under);
            EntityId parentId = parent?.Id ?? EntityId.None;
            int index = parent != null ? parent.Children.Count : Document.Asset.Entities.Count;

            Entity? root = _prefabs.Instantiate(Document, prefab, parentId, index);
            if (root == null)
            {
                Reject(prefab, "読み込めない、または循環している");
                return null;
            }
            if (root.DerivedFrom is Prefab.PrefabLink link
                && AssetId.IsValid
                && _prefabs.DependenciesOf(Document, link.InstanceId).Contains(AssetId))
            {
                Undo.Undo(); // Instantiate は 1 Undo エントリ = 取り消しで配置前へ戻る
                Reject(prefab, "この Prefab は(ネストの中で)自分自身を参照している");
                return null;
            }
            SelectEntity(root.Id);
            return root;
        }

        private Entity? PersistedAncestorOrSelf(Entity? entity)
        {
            Entity? current = entity;
            while (current != null && current.DerivedFrom != null)
            {
                EntityId parent = Document.Index.ParentOf(current.Id);
                current = parent.IsValid && Document.Index.TryGetEntity(parent, out Entity p) ? p : null;
            }
            return current;
        }

        private void Reject(AssetId prefab, string reason) =>
            _log?.Log(LogLevel.Warning, $"Prefab の配置を拒否({prefab}): {reason}", category: "Prefab");

        // コンポーネント追加は詳細パネル(DetailPanelViewModel のエンティティモード)側が担う
        // — レベルエディタと同じ配置・同じ RequireComponent 解決。

        /// <summary>
        /// 選択行を削除する(コンポーネント行ならコンポーネント、エンティティ行ならエンティティ)。
        /// ネスト Prefab は Unity と同じ規則: 配置(インスタンスのルート)は丸ごと取り除けるが、
        /// その中の個体・コンポーネントは消せない(構造を変えたいならそのネスト Prefab を開く)。
        /// </summary>
        [RelayCommand]
        public void DeleteSelected()
        {
            if (Selected is not { } selected || selected.Entity is not { } entity)
            {
                return;
            }
            if (selected.Component is { } component)
            {
                if (!CanRemoveComponent(component))
                {
                    Refuse("ネスト Prefab の中のコンポーネントは消せない(そのネスト Prefab を開いて編集)");
                    return;
                }
                if (EntityEdits.PlanRemoveComponent(entity, component) is { Error: null } plan)
                {
                    Document.ApplyLocalChanges(plan.Changes, "Remove Component");
                }
                return;
            }
            if (entity.DerivedFrom != null)
            {
                if (Prefab.PrefabLevelExtension.IsInstanceRoot(Document, entity))
                {
                    // 配置ごと(レコードも)取り除く。意味は document の拡張が決める(Outliner と同じ入口)。
                    Document.ApplyLocalChanges(Document.DeleteChangesFor(entity), "Remove Prefab Instance");
                }
                else
                {
                    Refuse("ネスト Prefab の中の個体は消せない(配置ごと消すか、そのネスト Prefab を開いて編集)");
                }
                return;
            }
            // Prefab はルート 1 個が前提。ルートは消せない。
            if (Document.Asset.Entities.Contains(entity) && Document.Asset.Entities.Count == 1)
            {
                return;
            }
            Document.ApplyLocalChanges(Document.DeleteChangesFor(entity), "Delete Entity");
        }

        /// <summary>行のダブルクリック。ネスト Prefab の中の個体なら、その Prefab を開く(解決は購読側 = Prefab を知る側)。</summary>
        public void ActivateSelected()
        {
            if (Selected?.Entity is { DerivedFrom: not null } entity)
            {
                _activation?.Publish(entity);
            }
        }

        private void Refuse(string reason) =>
            _log?.Log(LogLevel.Info, reason, category: "Prefab");

        [RelayCommand]
        public async Task SaveAsync()
        {
            if (_assets != null && _asset.AssetId.IsValid)
            {
                await _assets.SaveAsync(_asset);
                Document.ClearDirty(); // 保存完了 → シェルフの ● を消す
            }
        }

        // Ctrl+Z/Y(KeyBinding)。Undo プロパティと名前が衝突するため Edit 接尾辞。
        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();

        // 作り直しを跨いで覚える展開状態(ネストのルートは既定で畳むので、開いたものを編集のたびに畳み直さない)。
        private readonly Dictionary<EntityId, bool> _expanded = new();

        private void RebuildTree()
        {
            // ツリーは行数が小さい(Prefab 1 枚)ので素直に作り直す。選択は id で復元する。
            EntityId selectedEntity = Selected?.Entity?.Id ?? EntityId.None;
            ComponentId selectedComponent = Selected?.Component?.Id ?? default;
            RememberExpanded(Nodes);

            Nodes.Clear();
            foreach (Entity root in Document.Asset.Entities)
            {
                Nodes.Add(BuildNode(root));
            }

            Selected = FindNode(Nodes, selectedEntity, selectedComponent) ?? Nodes.FirstOrDefault();
        }

        private void RememberExpanded(IEnumerable<PrefabTreeNode> nodes)
        {
            foreach (PrefabTreeNode node in nodes)
            {
                if (!node.IsComponent && node.Entity is { } entity)
                {
                    _expanded[entity.Id] = node.IsExpanded;
                }
                RememberExpanded(node.Children);
            }
        }

        /// <summary>
        /// 行を組む。ネスト Prefab(派生個体)は Unity と同じ見せ方: 配置のルートは "Prefab" 行で既定は畳み、
        /// 中の個体は出すがコンポーネント行は出さない(値の編集は詳細パネル。構造はここでは変えられない)。
        /// </summary>
        private PrefabTreeNode BuildNode(Entity entity)
        {
            bool derived = entity.DerivedFrom != null;
            bool instanceRoot = derived && Prefab.PrefabLevelExtension.IsInstanceRoot(Document, entity);
            PrefabTreeNode node = PrefabTreeNode.ForEntity(entity, instanceRoot);
            if (_expanded.TryGetValue(entity.Id, out bool expanded))
            {
                node.IsExpanded = expanded;
            }
            if (!derived)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    node.Children.Add(PrefabTreeNode.ForComponent(entity, component));
                }
            }
            foreach (Entity child in entity.Children)
            {
                node.Children.Add(BuildNode(child));
            }
            return node;
        }

        private void SelectEntity(EntityId id) => Selected = FindNode(Nodes, id, default);

        private static PrefabTreeNode? FindNode(
            IEnumerable<PrefabTreeNode> nodes, EntityId entity, ComponentId component)
        {
            foreach (PrefabTreeNode node in nodes)
            {
                bool match = component.IsValid
                    ? node.Component?.Id == component
                    : !node.IsComponent && node.Entity?.Id == entity;
                if (match)
                {
                    return node;
                }
                if (FindNode(node.Children, entity, component) is { } found)
                {
                    return found;
                }
            }
            return null;
        }
    }
}
