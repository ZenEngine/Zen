using Avalonia.Controls;
using ZenEditor.CurveEditor.ViewModels;

namespace ZenEditor.CurveEditor.Views
{
    /// <summary>
    /// カーブ資産エディタのビュー。ロジックは <see cref="CurveAssetEditorViewModel"/>。ここは XAML バインドで済まない結線だけ:
    /// 初回レイアウトでの全体フレーミング(TimeViewport の幅が決まってから合わせ直す)。
    /// </summary>
    public partial class CurveAssetEditorView : UserControl
    {
        private bool _framed;

        public CurveAssetEditorView()
        {
            InitializeComponent();
            if (this.FindControl<Controls.Curves.CurveEditorView>("CurveView") is { } view)
            {
                view.SizeChanged += (_, e) =>
                {
                    if (_framed || e.NewSize.Width <= 0 || e.NewSize.Height <= 0) { return; }
                    _framed = true;
                    (DataContext as CurveAssetEditorViewModel)?.FrameAllCommand.Execute(null);
                };
            }
        }
    }
}
