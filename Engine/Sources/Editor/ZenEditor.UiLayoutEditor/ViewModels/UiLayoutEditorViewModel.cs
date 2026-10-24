using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.UI;
using ZenEditor.UiLayout;
using ZenEditor.UiLayoutEditor.Model;
using ZenEditor.UndoRedo;

namespace ZenEditor.UiLayoutEditor.ViewModels
{
    /// <summary>パレットの 1 項目(ネイティブの <c>ZEN_UI_REGISTER_WIDGET_PALETTE</c> 由来)。</summary>
    public sealed record UiPaletteItem(string TypeName, string Category, string DisplayName);

    /// <summary>パレットのカテゴリ(検索で絞った後の項目だけを持つ)。</summary>
    public sealed record UiPaletteCategory(string Name, IReadOnlyList<UiPaletteItem> Items);

    /// <summary>
    /// UI レイアウト 1 枚の編集タブ。パレット・階層(TreeDataGrid)・詳細パネルを束ねる。
    /// <list type="bullet">
    ///   <item>**ツリーが真実**。アセットの Markup は編集の度にツリーから作り直す(二重管理しない)。</item>
    ///   <item>構造編集と可否判定は <see cref="UiLayoutDocument"/>。置けるかどうかはネイティブのウィジェット作法だけで決まる。</item>
    ///   <item>Undo はタブローカル(<see cref="Undo"/>)。詳細パネルにも同じ履歴を渡すので、構造とプロパティが 1 本の履歴になる。</item>
    ///   <item>詳細パネルの Slot 欄(<c>_layoutParams</c>)は、選択ノードの**親**が読むフィールドだけに絞る(UMG の Slot)。</item>
    /// </list>
    /// </summary>
    public sealed partial class UiLayoutEditorViewModel : ObservableObject, IEditorTabDocument
    {
        /// <summary>子の配置パラメータを持つ UiWidget のフィールド名(C++ <c>UiWidget::_layoutParams</c>)。</summary>
        public const string LayoutParamsField = "_layoutParams";

        private const string SlotCategory = "Slot";

        private readonly UiLayoutAsset _asset;
        private readonly IAssetManager? _assets;
        private readonly ILogService? _log;
        private readonly List<UiPaletteItem> _allPaletteItems;
        private bool _applyingTreeSelection;

        public UiLayoutEditorViewModel(
            UiLayoutAsset asset,
            TypeRegistry registry,
            IUiWidgetCatalog catalog,
            IAssetManager? assets = null,
            AssetId assetId = default,
            string? virtualPath = null,
            IPropertyEditorRegistry? propertyEditors = null,
            IClipboardService? clipboard = null,
            ILogService? log = null)
        {
            _asset = asset;
            _assets = assets;
            _log = log;
            Registry = registry;
            Catalog = catalog;
            AssetId = assetId;
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? "UI Layout" : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && assets != null && assets.IsDirty(assetId);
            CatalogError = catalog.Error;

            _allPaletteItems = BuildPalette(catalog, registry);
            RebuildPaletteCategories();

            Details = new DetailPanelViewModel(
                undo: Undo,
                registry: registry,
                selection: new SelectionService(), // 本体の選択(シーン)とは無関係なので共有しない
                clipboard: clipboard,
                editors: propertyEditors,
                customizations: new DetailCustomizationRegistry(registry, new[] { new SlotCategoryRegistration(this) }))
            {
                PropertyFilter = IsDetailPropertyVisible,
            };
            // 値の編集(ドラッグ中の途中値を含む)= マークアップの作り直し(ライブプレビューの送出点)。
            Details.ValueChanged += () =>
            {
                SelectedNode?.NotifyDisplayNameChanged();
                CommitMarkup();
            };

            UiWidgetNode? root = UiLayoutJson.Parse(asset.Markup, registry, out string? error);
            Error = error;
            if (root != null)
            {
                Document = new UiLayoutDocument(root, registry, catalog, Undo);
                Document.StructureChanged += OnStructureChanged;
                Roots.Add(root);
            }

            Source = new HierarchicalTreeDataGridSource<UiWidgetNode>(Roots)
            {
                Columns =
                {
                    new HierarchicalExpanderColumn<UiWidgetNode>(
                        new TextColumn<UiWidgetNode, string>("Name", x => x.DisplayName, new GridLength(3, GridUnitType.Star)),
                        x => x.Children,
                        null,
                        x => x.IsExpanded),
                    new TextColumn<UiWidgetNode, string>(
                        "Type", x => x.Type.Name, new GridLength(2, GridUnitType.Star),
                        new TextColumnOptions<UiWidgetNode> { MinWidth = new GridLength(80, GridUnitType.Pixel) }),
                },
            };
            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SingleSelect = true;
                rowSelection.SelectionChanged += (_, _) =>
                {
                    // 構造変更の最中にツリーが自分で動かした選択は採らない(確定後に StructureChanged で選び直す)。
                    if (!_applyingTreeSelection && Document?.IsMutating != true)
                    {
                        SelectedNode = rowSelection.SelectedItem;
                    }
                };
            }

            Undo.Completed += OnUndoCompleted;
            if (_assets != null)
            {
                _assets.DirtyChanged += OnDirtyChanged;
            }

            SelectedNode = root;
        }

        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        public TypeRegistry Registry { get; }

        public IUiWidgetCatalog Catalog { get; }

        /// <summary>構造編集の本体。マークアップが読めなかったときは null(ツリーは空)。</summary>
        public UiLayoutDocument? Document { get; }

        public AssetId AssetId { get; }

        /// <summary>ルート 1 本(ツリー表示のため collection にする)。</summary>
        public ObservableCollection<UiWidgetNode> Roots { get; } = new();

        /// <summary>階層パネルのソース(行ドラッグで並べ替え・親の付け替え)。</summary>
        public HierarchicalTreeDataGridSource<UiWidgetNode> Source { get; }

        /// <summary>選択ノードのプロパティ(Slot 欄は親に応じて絞られる)。</summary>
        public DetailPanelViewModel Details { get; }

        /// <summary>検索で絞った後のパレット(カテゴリはネイティブの登録順、項目は表示名順)。</summary>
        public ObservableCollection<UiPaletteCategory> PaletteCategories { get; } = new();

        [ObservableProperty]
        public partial string PaletteSearch { get; set; } = string.Empty;

        /// <summary>ウィジェット作法が読めなかった理由(パレットが空になる)。読めていれば null。</summary>
        public string? CatalogError { get; }

        /// <summary>マークアップが読めなかった理由(読めていれば null)。</summary>
        [ObservableProperty]
        public partial string? Error { get; set; }

        [ObservableProperty]
        public partial UiWidgetNode? SelectedNode { get; set; }

        [ObservableProperty]
        public partial string AssetTitle { get; set; }

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        [ObservableProperty]
        public partial string StatusText { get; set; } = string.Empty;

        /// <summary>ツリー/プロパティが変わり Markup を作り直した(ライブプレビューの送出点)。</summary>
        public event Action<string>? MarkupChanged;

        /// <summary>現在のマークアップ(ライブプレビューへ送る全量)。</summary>
        public string Markup => _asset.Markup;

        // ===== ライブプレビュー(ランタイムがこのマークアップを表示する。UiLayoutEditor.md P2) =====

        /// <summary>
        /// 選択ノードのパス = ルートからの子インデックス列("0/2/1"、ルート = "")。ランタイムはマークアップの children の
        /// 並び(GetDataChildren)で同じノードを引く。選択が無ければ "-"(= ランタイム側で選択なし)。
        /// </summary>
        public string SelectedPath => SelectedNode is { } node && Roots.Count > 0 && Roots[0].IsSelfOrAncestorOf(node)
            ? string.Join('/', node.PathFromRoot())
            : "-";

        /// <summary>パスでノードを選ぶ(プレビューでのクリック)。解決できなければ false。</summary>
        public bool SelectByPath(string path)
        {
            if (FindByPath(path) is not { } node)
            {
                return false;
            }
            SelectedNode = node;
            return true;
        }

        /// <summary>
        /// プレビューでのドラッグ移動の確定(ランタイムは離した時点の anchorOffset を返す)。ツリーへ書いて Undo 1 件にし、
        /// そのノードを選ぶ。書けなければ(親が位置を読まない・パスが古い)false = マークアップを送り直して表示を戻す。
        /// </summary>
        public bool ApplyPreviewMove(string path, float x, float y)
        {
            if (Document == null || FindByPath(path) is not { } node)
            {
                return false;
            }
            SelectedNode = node;
            if (!Document.SetAnchorOffset(node, x, y))
            {
                return false;
            }
            Details.RefreshValues();
            return true;
        }

        private UiWidgetNode? FindByPath(string path)
        {
            if (Roots.Count == 0)
            {
                return null;
            }
            UiWidgetNode node = Roots[0];
            if (path.Length > 0)
            {
                foreach (string part in path.Split('/'))
                {
                    if (!int.TryParse(part, out int index) || index < 0 || index >= node.Children.Count)
                    {
                        return null;
                    }
                    node = node.Children[index];
                }
            }
            return node;
        }

        /// <summary>プレビューの状態(null = 表示できている / 文字 = 接続待ちや読めなかった理由)。</summary>
        [ObservableProperty]
        public partial string? PreviewStatus { get; set; }

        /// <summary>
        /// プレビューの決めた解像度(UMG のデザイナーと同じ)。UI はこの大きさで並べ、枠に収まる倍率で映す
        /// = ペインの大きさでレイアウトが変わらない。アセットには保存しない(見る側の設定)。
        /// </summary>
        [ObservableProperty]
        public partial UiPreviewResolution PreviewResolution { get; set; } = UiPreviewResolution.Presets[0];

        public IReadOnlyList<UiPreviewResolution> PreviewResolutions => UiPreviewResolution.Presets;

        // ===== タブ契約 =====

        public string TabTitle => AssetTitle;

        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));

        public Action? CloseWindow { get; private set; }

        Action? IEditorTabDocument.CloseTab { set => CloseWindow = value; }

        void IEditorTabDocument.OnTabClosed() => Detach();

        public void Detach()
        {
            Undo.Completed -= OnUndoCompleted;
            if (_assets != null)
            {
                _assets.DirtyChanged -= OnDirtyChanged;
            }
            if (Document != null)
            {
                Document.StructureChanged -= OnStructureChanged;
            }
        }

        // ===== 選択と詳細パネル =====

        partial void OnSelectedNodeChanged(UiWidgetNode? value)
        {
            OnPropertyChanged(nameof(SelectedPath));
            SyncTreeSelection(value);
            if (value != null)
            {
                Details.SetObject(value.Type, value.Properties);
            }
            else
            {
                Details.SetObjects(Array.Empty<(ZnClass, IPropertyTarget)>());
            }
            UpdateStatus();
            DeleteSelectedCommand.NotifyCanExecuteChanged();
            DuplicateSelectedCommand.NotifyCanExecuteChanged();
            MoveUpCommand.NotifyCanExecuteChanged();
            MoveDownCommand.NotifyCanExecuteChanged();
        }

        private const string RootWidgetTypeName = "UiWidget";

        /// <summary>選択ノードの親が配置に使うフィールド(Slot 欄に出すもの)。親が無い/不明なら空。</summary>
        public IReadOnlySet<string> SelectedSlotFields =>
            SelectedNode?.Parent is { } parent && Document?.Describe(parent) is { } descriptor
                ? descriptor.SlotFields
                : EmptySlotFields;

        private static readonly IReadOnlySet<string> EmptySlotFields = new HashSet<string>();

        /// <summary>
        /// 詳細パネルの行の絞り込み。<c>_layoutParams</c> は親が読むフィールドだけ、親が 1 つも読まないなら行ごと出さない。
        /// </summary>
        private bool IsDetailPropertyVisible(PropertyHandle handle)
        {
            string path = handle.Path;
            if (path == LayoutParamsField)
            {
                return SelectedSlotFields.Count > 0;
            }
            string prefix = LayoutParamsField + ".";
            if (path.StartsWith(prefix, StringComparison.Ordinal) && path.IndexOf('.', prefix.Length) < 0)
            {
                return SelectedSlotFields.Contains(path[prefix.Length..]);
            }
            return true;
        }

        private void SyncTreeSelection(UiWidgetNode? node)
        {
            if (Source.RowSelection is not { } rowSelection || _applyingTreeSelection)
            {
                return;
            }
            _applyingTreeSelection = true;
            try
            {
                if (node == null || Roots.Count == 0 || !Roots[0].IsSelfOrAncestorOf(node))
                {
                    rowSelection.Clear();
                    return;
                }
                IndexPath path = new IndexPath(0);
                foreach (int index in node.PathFromRoot())
                {
                    Source.Expand(path); // 折りたたまれた親の下の行も選べるように
                    path = path.Append(index);
                }
                rowSelection.SelectedIndex = path;
            }
            finally
            {
                _applyingTreeSelection = false;
            }
        }

        private void UpdateStatus()
        {
            if (SelectedNode is not { } node)
            {
                StatusText = string.Empty;
                return;
            }
            UiWidgetDescriptor? descriptor = Document?.Describe(node);
            string children = descriptor switch
            {
                null => "unknown to the widget catalog",
                { MaxChildren: 0 } => "no children",
                { MaxChildren: null } => $"{node.Children.Count} children",
                { MaxChildren: { } max } => $"{node.Children.Count}/{max} children",
            };
            string parent = node.Parent is { } p ? $" in {p.Type.Name}" : " (root)";
            StatusText = $"{node.Type.Name}{parent} — {children}";
        }

        // ===== パレット =====

        private static List<UiPaletteItem> BuildPalette(IUiWidgetCatalog catalog, TypeRegistry registry) =>
            catalog.Widgets
                .Where(w => w.PalettePath != null && registry.FindClass(w.TypeName) != null)
                .Select(w => new UiPaletteItem(w.TypeName, w.PaletteCategory, w.PaletteName))
                .ToList();

        partial void OnPaletteSearchChanged(string value) => RebuildPaletteCategories();

        private void RebuildPaletteCategories()
        {
            string query = PaletteSearch.Trim();
            PaletteCategories.Clear();
            // カテゴリはネイティブの登録順(最初に現れた順)。
            foreach (IGrouping<string, UiPaletteItem> group in _allPaletteItems.GroupBy(i => i.Category))
            {
                UiPaletteItem[] items = group
                    .Where(i => query.Length == 0
                        || i.DisplayName.Contains(query, StringComparison.OrdinalIgnoreCase)
                        || i.TypeName.Contains(query, StringComparison.OrdinalIgnoreCase))
                    .OrderBy(i => i.DisplayName, StringComparer.OrdinalIgnoreCase)
                    .ToArray();
                if (items.Length > 0)
                {
                    PaletteCategories.Add(new UiPaletteCategory(group.Key, items));
                }
            }
        }

        /// <summary>パレット項目のダブルクリック: 選択の子へ、入らなければ直後の兄弟へ、それも無理ならルートへ。</summary>
        public UiWidgetNode? AddFromPalette(string typeName)
        {
            if (Document?.DefaultPlacement(SelectedNode) is not { } placement)
            {
                StatusText = $"{typeName} cannot be placed here.";
                return null;
            }
            return Insert(typeName, placement.Parent, placement.Index);
        }

        // ===== ドラッグ&ドロップ(View は位置を渡すだけ。判定とコミットは Document) =====

        /// <summary>パレットの型を行 <paramref name="target"/> の <paramref name="position"/> へ置けるか。</summary>
        public bool CanDropNew(string typeName, UiWidgetNode target, UiDropPosition position) =>
            Registry.FindClass(typeName) != null && Document?.ResolveDrop(target, position) != null;

        public UiWidgetNode? DropNew(string typeName, UiWidgetNode target, UiDropPosition position) =>
            Document?.ResolveDrop(target, position) is { } placement
                ? Insert(typeName, placement.Parent, placement.Index)
                : null;

        /// <summary>既存ノードを行 <paramref name="target"/> の <paramref name="position"/> へ動かせるか。</summary>
        public bool CanMoveTo(UiWidgetNode node, UiWidgetNode target, UiDropPosition position) =>
            Document?.ResolveDrop(target, position, moving: node) != null;

        public bool MoveTo(UiWidgetNode node, UiWidgetNode target, UiDropPosition position) =>
            Document?.ResolveDrop(target, position, moving: node) is { } placement
            && Document.Move(node, placement.Parent, placement.Index);

        private UiWidgetNode? Insert(string typeName, UiWidgetNode parent, int index)
        {
            UiWidgetNode? node = Document?.Insert(typeName, parent, index);
            if (node != null)
            {
                parent.IsExpanded = true;
            }
            return node;
        }

        // ===== 構造コマンド =====

        [RelayCommand(CanExecute = nameof(CanEditSelected))]
        private void DeleteSelected()
        {
            if (SelectedNode is { } node)
            {
                Document?.Remove(node);
            }
        }

        [RelayCommand(CanExecute = nameof(CanEditSelected))]
        private void DuplicateSelected()
        {
            if (SelectedNode is { } node && Document?.Duplicate(node) == null)
            {
                StatusText = $"{node.Parent?.Type.Name} has no room for another child.";
            }
        }

        [RelayCommand(CanExecute = nameof(CanEditSelected))]
        private void MoveUp()
        {
            if (SelectedNode is { } node)
            {
                Document?.MoveBy(node, -1);
            }
        }

        [RelayCommand(CanExecute = nameof(CanEditSelected))]
        private void MoveDown()
        {
            if (SelectedNode is { } node)
            {
                Document?.MoveBy(node, +1);
            }
        }

        /// <summary>ルート以外が選ばれているか(ルートは消せない・動かせない)。</summary>
        private bool CanEditSelected() => SelectedNode?.Parent != null;

        private void OnStructureChanged(UiStructureChange change)
        {
            // Undo/Redo で戻ってきたノードも見えるように、祖先を開く(子が入った後なので安全)。
            for (UiWidgetNode? ancestor = change.Focus?.Parent; ancestor != null; ancestor = ancestor.Parent)
            {
                ancestor.IsExpanded = true;
            }
            if (change.Focus != null && !ReferenceEquals(change.Focus, SelectedNode))
            {
                SelectedNode = change.Focus;
            }
            else
            {
                // 同じノードのまま親が変わった(移動)= Slot 欄の中身とパスが変わる。
                OnPropertyChanged(nameof(SelectedPath));
                Details.Refresh();
                SyncTreeSelection(SelectedNode);
                UpdateStatus();
            }
        }

        // ===== Undo / dirty / 保存 =====

        private void OnUndoCompleted(UndoCompletedEventArgs e)
        {
            if (e.Changes.Any(c => c.AffectsContent))
            {
                MarkDirty();
            }
            CommitMarkup();
            if (e.Origin is UndoOrigin.Undo or UndoOrigin.Redo)
            {
                // プロパティの Undo は値だけ戻る。表示名(semanticName)と詳細パネルの値を読み直す。
                foreach (UiWidgetNode node in Roots.SelectMany(Flatten))
                {
                    node.NotifyDisplayNameChanged();
                }
                Details.RefreshValues();
            }
            MoveUpCommand.NotifyCanExecuteChanged();
            MoveDownCommand.NotifyCanExecuteChanged();
        }

        private static IEnumerable<UiWidgetNode> Flatten(UiWidgetNode node) =>
            new[] { node }.Concat(node.Children.SelectMany(Flatten));

        /// <summary>ツリー → マークアップ。構造・プロパティ編集のたびに呼ぶ。</summary>
        public void CommitMarkup()
        {
            if (Roots.Count == 0)
            {
                return;
            }
            string markup = UiLayoutJson.Write(Roots[0]);
            if (markup == _asset.Markup)
            {
                return;
            }
            _asset.Markup = markup;
            MarkupChanged?.Invoke(markup);
        }

        private void MarkDirty()
        {
            if (_assets != null && AssetId.IsValid)
            {
                _assets.MarkDirty(AssetId);
            }
            IsDirty = true;
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id == AssetId)
            {
                Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
            }
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (_assets == null || !AssetId.IsValid)
            {
                return;
            }
            CommitMarkup();
            try
            {
                await _assets.SaveAsync(_asset);
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Failed to save UI layout '{AssetTitle}': {ex.Message}", "UiLayout");
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();

        /// <summary>
        /// 詳細パネルの customization: <c>_layoutParams</c> を「Slot (親の型)」カテゴリの先頭へ移す(UMG の Slot 欄)。
        /// 中のフィールドの絞り込みは <see cref="IsDetailPropertyVisible"/>。
        /// </summary>
        private sealed class SlotCategoryRegistration(UiLayoutEditorViewModel owner) : IDetailCustomizationRegistration
        {
            public TypeId ClassId => RootWidgetTypeName;

            public IDetailCustomization Create() => new SlotCategoryCustomization(owner);

            private sealed class SlotCategoryCustomization(UiLayoutEditorViewModel owner) : IDetailCustomization
            {
                public void CustomizeDetails(IDetailLayoutBuilder builder)
                {
                    string parent = owner.SelectedNode?.Parent?.Type.Name ?? string.Empty;
                    builder.MoveProperty(LayoutParamsField, SlotCategory);
                    builder.EditCategory(SlotCategory, $"Slot ({parent})", sortOrder: -1);
                }
            }
        }
    }
}
