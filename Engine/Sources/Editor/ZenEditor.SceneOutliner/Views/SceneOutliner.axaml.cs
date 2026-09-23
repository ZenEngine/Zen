using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI.Controls;

namespace ZenEditor.SceneOutliner.Views
{
    public partial class SceneOutliner : UserControl
    {
        private IReadOnlyList<AbstractSceneOutlinerTreeItem> _draggedItems =
            new List<AbstractSceneOutlinerTreeItem>();

        private SceneOutlinerViewModel? _vm;

        // SHIFT + エクスパンダ = 部分木ごと開閉(ソースのモデル型が要るので添付プロパティにできない)。
        private System.IDisposable? _subtreeToggle;

        public SceneOutliner()
        {
            InitializeComponent();
            DataContextChanged += OnDataContextChanged;
            // アセットドロップ(コンテンツブラウザ → アウトライナー = Prefab 等の実体化)。
            // TreeDataGrid 自身の DragOver は行ドラッグ以外を None にするが Handled は立てないので、
            // ここ(UserControl 層・バブル後段)でアセットペイロードだけ受理し直す。
            AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            AddHandler(DragDrop.DropEvent, OnAssetDrop);
            // 行ダブルクリック = アクティベート。View は行→VM の橋のみ(意味付けは VM/購読側)。
            AddHandler(Gestures.DoubleTappedEvent, OnRowDoubleTapped);
        }

        // 行のダブルクリックを VM へ渡す。エクスパンダ(ToggleButton)やリネーム編集欄上は対象外。
        private void OnRowDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (e.Handled || e.Source is not Avalonia.Visual source)
            {
                return;
            }
            if (source.FindAncestorOfType<Avalonia.Controls.Primitives.ToggleButton>(includeSelf: true) != null
                || source.FindAncestorOfType<TextBox>(includeSelf: true) != null)
            {
                return;
            }
            var row = source.FindAncestorOfType<Avalonia.Controls.Primitives.TreeDataGridRow>();
            _vm?.ActivateItem(row?.Model as AbstractSceneOutlinerTreeItem);
        }

        // ===== アセットドロップ(コンテンツブラウザ →) =====

        private void OnAssetDragOver(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return; // 行ドラッグ等は TreeDataGrid 既定の処理に任せる
            }
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            bool ok = _vm?.CanDropAssets(payload) == true;
            // 受理時は入ってくる値(=ドラッグ源の許可集合)を保つ。上書きすると許可外=×になる。
            e.DragEffects = ok ? e.DragEffects : DragDropEffects.None;
            e.Handled = true;
        }

        private void OnAssetDrop(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return;
            }
            e.Handled = true;
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            // ドロップ先の行(エンティティ)を e.Source の祖先から求める。行外=ルートへ。
            var row = (e.Source as Avalonia.Visual)?.FindAncestorOfType<Avalonia.Controls.Primitives.TreeDataGridRow>();
            _vm?.DropAssets(payload, row?.Model as AbstractSceneOutlinerTreeItem);
        }

        private void OnDataContextChanged(object? sender, System.EventArgs e)
        {
            if (_vm != null)
            {
                _vm.ScrollToRowRequested -= OnScrollToRowRequested;
            }
            _subtreeToggle?.Dispose();
            _subtreeToggle = null;
            _vm = DataContext as SceneOutlinerViewModel;
            if (_vm != null)
            {
                _vm.ScrollToRowRequested += OnScrollToRowRequested;
                // SHIFT + エクスパンダ = 部分木ごと開閉(TreeView 一般の作法)。階層ソースは VM が持つので、
                // DataContext が定まってから結ぶ。
                if (this.FindControl<TreeDataGrid>("Tree") is { } tree)
                {
                    _subtreeToggle = TreeDataGridSubtreeToggle.Attach(tree, _vm.Source);
                }
            }
        }

        // 外部選択(ランタイムのピッキング等)で選ばれた行を表示領域へ。祖先展開直後のレイアウト確定後に実行する。
        private void OnScrollToRowRequested(int rowIndex)
        {
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                this.FindControl<TreeDataGrid>("Tree")?.RowsPresenter?.BringIntoView(rowIndex);
            }, Avalonia.Threading.DispatcherPriority.Background);
        }

        // リネーム(F2)は中央のコマンド/キーマップ(Outliner.Rename)へ統一。InputManager が
        // フォーカススコープ(ui:InputScope.Name="Outliner")を見て発火するため、ここでは扱わない。

        // ドラッグ開始: 対象アイテムを覚えておく。
        private void OnRowDragStarted(object? sender, TreeDataGridRowDragStartedEventArgs e)
        {
            _draggedItems = e.Models.OfType<AbstractSceneOutlinerTreeItem>().ToList();
        }

        // ドラッグ中: Model 層の検証に応じてドロップ可否(エフェクト)を出す。
        private void OnRowDragOver(object? sender, TreeDataGridRowDragEventArgs e)
        {
            var target = e.TargetRow?.Model as AbstractSceneOutlinerTreeItem;
            if (DataContext is not SceneOutlinerViewModel vm || !vm.CanDrop(_draggedItems, target, e.Position))
            {
                e.Inner.DragEffects = DragDropEffects.None;
            }
        }

        // ドロップ: TreeDataGrid 既定の移動を抑止し、Model 経由でコミットする。
        private void OnRowDrop(object? sender, TreeDataGridRowDragEventArgs e)
        {
            e.Handled = true; // 既定の自動移動をさせない
            var target = e.TargetRow?.Model as AbstractSceneOutlinerTreeItem;
            if (DataContext is SceneOutlinerViewModel vm)
            {
                vm.PerformDrop(_draggedItems, target, e.Position);
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
