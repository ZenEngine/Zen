using Avalonia.Controls;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;

namespace ZenEditor.App.Views
{
    public partial class LogPanelView : UserControl
    {
        private LogPanelViewModel? _vm;

        public LogPanelView()
        {
            InitializeComponent();
            DataContextChanged += OnDataContextChanged;
        }

        private void OnDataContextChanged(object? sender, System.EventArgs e)
        {
            if (_vm != null)
            {
                _vm.ScrollToEndRequested -= ScrollToEnd;
            }
            _vm = DataContext as LogPanelViewModel;
            if (_vm != null)
            {
                _vm.ScrollToEndRequested += ScrollToEnd;
            }
        }

        private void ScrollToEnd()
        {
            // レイアウト確定後に末尾へ。
            Dispatcher.UIThread.Post(() =>
            {
                int count = List.ItemCount;
                if (count > 0)
                {
                    List.ScrollIntoView(count - 1);
                }
            }, DispatcherPriority.Background);
        }
    }
}
