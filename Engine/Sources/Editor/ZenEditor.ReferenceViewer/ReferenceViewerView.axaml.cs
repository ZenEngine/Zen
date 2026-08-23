using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;
using ZenEditor.UI;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>
    /// リファレンスビューア(EditorTabWindow のタブとして開く)。グラフの内容は
    /// <see cref="ReferenceViewerViewModel"/> が持ち、ここはビュー都合
    /// (FitToScreen・ダブルクリックの再中心化・ノード右クリックメニュー)だけを扱う。
    /// </summary>
    public partial class ReferenceViewerView : UserControl
    {
        // 右ドラッグでパンしたとみなす移動量(px)。これ未満の右クリックはコンテキストメニュー
        // (MaterialEditorView と同じ値)。
        private const double RightClickPanThreshold = 4.0;

        // ダブルクリックで検出した再センタ先。適用は**ポインタ解放後**まで延期する:
        // DoubleTapped は 2 回目の「押下」で発火するため、その場で Rebuild するとジェスチャの最中に
        // 押下中のノードごとビジュアルツリーが差し替わり、解放イベントが行き場を失って
        // 入力状態(暗黙キャプチャ/Nodify の状態機械)が壊れる=以後パンが効かなくなる。
        private AssetId _pendingRecenter;

        // ノードコンテキストメニュー用: 右ボタン押下位置(離した位置との移動量でパンと区別)。
        private Point? _rightPressPoint;

        public ReferenceViewerView()
        {
            InitializeComponent();
            ZenEditor.UI.Controls.NodifyEditorStateRecovery.Attach(Editor); // 固着した選択/パン状態の回収
            ZenEditor.UI.Controls.NodifyAnchorRefresh.Attach(Editor); // 再ドック後の接続線アンカーずれの回収
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ReferenceViewerViewModel vm)
                {
                    // 組み直し後、レイアウト(アンカー計算)が済んでから全体を画面に収める。
                    vm.GraphChanged += () =>
                        Dispatcher.UIThread.Post(() => Editor.FitToScreen(), DispatcherPriority.Background);
                }
            };
            // 再センタの実行点: ダブルクリックの解放が処理しきってから(Post で 1 拍置く)。
            Editor.AddHandler(PointerReleasedEvent, (_, _) =>
            {
                if (!_pendingRecenter.IsValid || DataContext is not ReferenceViewerViewModel vm)
                {
                    return;
                }
                AssetId id = _pendingRecenter;
                _pendingRecenter = default;
                Dispatcher.UIThread.Post(() => _ = vm.NavigateToAsync(id), DispatcherPriority.Background);
            }, RoutingStrategies.Tunnel | RoutingStrategies.Bubble, handledEventsToo: true);

            // ノード右クリック → コンテキストメニュー。Nodify は ContextRequested を出さない
            // (MaterialEditorView と同じ理由)ため、右ボタンの押下/解放を自前で捌く。
            Editor.AddHandler(PointerPressedEvent, OnEditorRightPressed, handledEventsToo: true);
            Editor.AddHandler(PointerReleasedEvent, OnEditorRightReleased, handledEventsToo: true);
        }

        private void OnEditorRightPressed(object? sender, PointerPressedEventArgs e)
        {
            _rightPressPoint = e.GetCurrentPoint(this).Properties.IsRightButtonPressed
                ? e.GetPosition(this)
                : null;
        }

        private void OnEditorRightReleased(object? sender, PointerReleasedEventArgs e)
        {
            if (e.InitialPressMouseButton != MouseButton.Right)
            {
                return;
            }
            Point? press = _rightPressPoint;
            _rightPressPoint = null;
            // 右ドラッグ(パン)後の離しではメニューを出さない。
            if (press is { } p)
            {
                Point now = e.GetPosition(this);
                double dx = now.X - p.X, dy = now.Y - p.Y;
                if (Math.Sqrt(dx * dx + dy * dy) > RightClickPanThreshold)
                {
                    return;
                }
            }
            // ヒットした要素から VM(ノード)まで DataContext を遡る(ノード外の右クリックは無視)。
            StyledElement? element = e.Source as StyledElement;
            while (element != null)
            {
                if (element.DataContext is ReferenceNodeViewModel node)
                {
                    if (TryOpenNodeContextMenu(node))
                    {
                        e.Handled = true;
                    }
                    return;
                }
                element = element.Parent;
            }
        }

        /// <summary>
        /// 中央メニューシステム(IMenuService)からノードメニューを構築して開く。
        /// Source=クリックされたノード VM(コマンド側はここから AssetId を得る)。開いたら true。
        /// </summary>
        private bool TryOpenNodeContextMenu(ReferenceNodeViewModel node)
        {
            IMenuService? menus = EditorUI.Menus;
            if (menus == null)
            {
                return false;
            }
            var ctx = new CommandContext
            {
                Source = node,
                Selection = new object[] { node },
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            IReadOnlyList<MenuNode> nodes = menus.Build(ReferenceViewerMenus.NodeContextMenu, ctx);
            if (nodes.Count == 0)
            {
                return false;
            }
            var menu = new ContextMenu { ItemsSource = AvaloniaMenuFactory.BuildItems(nodes) };
            menu.Open(Editor); // 既定 Placement=Pointer: マウス位置に出る
            return true;
        }

        /// <summary>マウスの戻る/進むボタンで履歴ナビゲーションする(コンテンツブラウザと同じ流儀)。</summary>
        private void OnPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            if (DataContext is not ReferenceViewerViewModel vm)
            {
                return;
            }

            PointerUpdateKind kind = e.GetCurrentPoint(this).Properties.PointerUpdateKind;
            if (kind == PointerUpdateKind.XButton1Pressed)
            {
                if (vm.GoBackCommand.CanExecute(null))
                {
                    vm.GoBackCommand.Execute(null);
                }
                e.Handled = true;
            }
            else if (kind == PointerUpdateKind.XButton2Pressed)
            {
                if (vm.GoForwardCommand.CanExecute(null))
                {
                    vm.GoForwardCommand.Execute(null);
                }
                e.Handled = true;
            }
        }

        // ノードのダブルクリック: そのアセットを中心にして掘り進む(スナップショットは使い回し)。
        // ここでは対象を記録するだけで、グラフの組み直しはポインタ解放後(上のハンドラ)。
        private void OnEditorDoubleTapped(object? sender, TappedEventArgs e)
        {
            // ヒットした要素から VM(ノード)まで DataContext を遡る(ノード外のダブルクリックは無視)。
            StyledElement? element = e.Source as StyledElement;
            while (element != null)
            {
                if (element.DataContext is ReferenceNodeViewModel node)
                {
                    e.Handled = true;
                    _pendingRecenter = node.Id;
                    return;
                }
                element = element.Parent;
            }
        }
    }
}
