using Avalonia.Controls;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// StaticMesh プレビューの独立ウィンドウ。中身は <see cref="MeshPreviewView"/>
    /// (ランタイム第 2 窓の SetParent 埋め込み)。生成/再利用は composition root(App)が持つ。
    /// クローズで ExternalHwndHost が破棄され、サービス経由でランタイム側の窓も隠れる。
    /// </summary>
    public partial class MeshPreviewWindow : Window
    {
        public MeshPreviewWindow()
        {
            InitializeComponent();
        }
    }
}
