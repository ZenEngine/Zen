using System;
using Avalonia.Controls;
using ZenEditor.App.Viewport;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// StaticMesh プレビューの独立ウィンドウ(メッシュごとに 1 枚)。中身は <see cref="MeshPreviewView"/>
    /// (ランタイム第 2 窓の SetParent 埋め込み)。生成は composition root(App)が持つ。
    /// クローズで ExternalHwndHost が破棄され、サービス経由でランタイム側の窓もプールへ返る。
    /// メニューバーは VM(<see cref="ViewModels.MeshPreviewViewModel.MenuBarItems"/>)が中央
    /// IMenuService から構築し、ここは ItemsSource バインドで表示するだけ。
    /// </summary>
    public partial class MeshPreviewWindow : Window
    {
        public MeshPreviewWindow()
        {
            InitializeComponent();
        }
    }

    /// <summary>
    /// <see cref="MeshPreviewWindow"/> を <see cref="IPreviewWindowShell"/> として MeshPreviewService へ渡す薄い殻
    /// (サービスは Avalonia の Window 型を知らない=依存方向を保つ)。
    /// </summary>
    public sealed class MeshPreviewWindowShell : IPreviewWindowShell
    {
        private readonly MeshPreviewWindow _window;

        public MeshPreviewWindowShell(ulong sessionId, MeshPreviewWindow window)
        {
            SessionId = sessionId;
            _window = window;
            _window.Closed += (_, _) => Closed?.Invoke();
        }

        public ulong SessionId { get; }
        public event Action? Closed;
        public void Activate() => _window.Activate();
        public void Close() => _window.Close();
    }
}
