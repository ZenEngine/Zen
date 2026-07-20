using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Threading;
using ZenEditor.Core.Assets;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>
    /// リファレンスビューア。グラフの内容は <see cref="ReferenceViewerViewModel"/> が持ち、
    /// ここはビュー都合(FitToScreen・ダブルクリックの再中心化)だけを扱う。
    /// </summary>
    public partial class ReferenceViewerWindow : Window
    {
        // ダブルクリックで検出した再センタ先。適用は**ポインタ解放後**まで延期する:
        // DoubleTapped は 2 回目の「押下」で発火するため、その場で Rebuild するとジェスチャの最中に
        // 押下中のノードごとビジュアルツリーが差し替わり、解放イベントが行き場を失って
        // 入力状態(暗黙キャプチャ/Nodify の状態機械)が壊れる=以後パンが効かなくなる。
        private AssetId _pendingRecenter;

        public ReferenceViewerWindow()
        {
            InitializeComponent();
            ZenEditor.UI.Controls.NodifyEditorStateRecovery.Attach(Editor); // 固着した選択/パン状態の回収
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
                Dispatcher.UIThread.Post(() => _ = vm.RecenterAsync(id), DispatcherPriority.Background);
            }, RoutingStrategies.Tunnel | RoutingStrategies.Bubble, handledEventsToo: true);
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
