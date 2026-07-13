using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// リファレンスビューア。グラフの内容は <see cref="ReferenceViewerViewModel"/> が持ち、
    /// ここはビュー都合(FitToScreen・ダブルクリックの再中心化)だけを扱う。
    /// </summary>
    public partial class ReferenceViewerWindow : Window
    {
        public ReferenceViewerWindow()
        {
            InitializeComponent();
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ReferenceViewerViewModel vm)
                {
                    // 組み直し後、レイアウト(アンカー計算)が済んでから全体を画面に収める。
                    vm.GraphChanged += () =>
                        Dispatcher.UIThread.Post(() => Editor.FitToScreen(), DispatcherPriority.Background);
                }
            };
        }

        // ノードのダブルクリック: そのアセットを中心にして掘り進む(スナップショットは使い回し)。
        private void OnEditorDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (DataContext is not ReferenceViewerViewModel vm)
            {
                return;
            }
            // ヒットした要素から VM(ノード)まで DataContext を遡る(ノード外のダブルクリックは無視)。
            StyledElement? element = e.Source as StyledElement;
            while (element != null)
            {
                if (element.DataContext is ReferenceNodeViewModel node)
                {
                    e.Handled = true;
                    _ = vm.RecenterAsync(node.Id);
                    return;
                }
                element = element.Parent;
            }
        }
    }
}
