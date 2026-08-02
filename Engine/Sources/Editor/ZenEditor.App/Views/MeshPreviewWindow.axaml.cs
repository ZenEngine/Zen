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
    /// <see cref="MeshPreviewWindow"/> を <see cref="ZenEditor.RuntimePreview.IPreviewWindowShell"/> として
    /// AssetPreviewService へ渡す薄い殻(サービスは Avalonia の Window 型も VM も知らない=依存方向を保つ)。
    /// VM の後始末(Detach=購読解除)も窓クローズに合わせてここで行う。
    /// </summary>
    public sealed class MeshPreviewWindowShell : ZenEditor.RuntimePreview.IPreviewWindowShell
    {
        private readonly MeshPreviewWindow _window;
        private readonly ViewModels.MeshPreviewViewModel _vm;

        public MeshPreviewWindowShell(ulong sessionId, MeshPreviewWindow window, ViewModels.MeshPreviewViewModel vm)
        {
            SessionId = sessionId;
            _window = window;
            _vm = vm;
            _window.Closed += (_, _) =>
            {
                _vm.Detach(); // DirtyChanged 購読の解除(VM は窓ごと=リーク防止)
                Closed?.Invoke();
            };
        }

        public ulong SessionId { get; }

        /// <summary>埋め込み先(View の AttachHost で VM が捕捉済み)。</summary>
        public ZenEditor.Controls.ExternalHwndHost? Host => _vm.Host;

        public event Action? Closed;
        public void Activate() => _window.Activate();
        public void Close() => _window.Close();
    }
}
