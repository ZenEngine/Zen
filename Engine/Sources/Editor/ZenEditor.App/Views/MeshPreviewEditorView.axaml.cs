using System;
using Avalonia.Controls;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// StaticMesh プレビューのタブコンテンツ(メッシュごとに 1 タブ。<see cref="EditorTabWindow"/> に載る)。
    /// 中身は <see cref="MeshPreviewView"/>(ランタイム第 2 窓の SetParent 埋め込み)。生成は
    /// composition root(App)が持つ。タブクローズで ExternalHwndHost が破棄され、
    /// サービス経由でランタイム側の窓もプールへ返る。
    /// メニューバーは VM(<see cref="ViewModels.MeshPreviewViewModel.MenuBarItems"/>)が中央
    /// IMenuService から構築し、タブ(<see cref="EditorTab.MenuItems"/>)経由でタブ窓が表示する。
    /// </summary>
    public partial class MeshPreviewEditorView : UserControl
    {
        public MeshPreviewEditorView()
        {
            InitializeComponent();
        }
    }

    /// <summary>
    /// メッシュプレビュータブを <see cref="ZenEditor.RuntimePreview.IPreviewWindowShell"/> として
    /// AssetPreviewService へ渡す薄い殻(サービスは Avalonia のタブ型も VM も知らない=依存方向を保つ)。
    /// VM の後始末(Detach)はタブ化契約(IEditorTabDocument.OnTabClosed)側が行う。
    /// </summary>
    public sealed class MeshPreviewWindowShell : ZenEditor.RuntimePreview.IPreviewWindowShell
    {
        private readonly EditorTab _tab;
        private readonly ViewModels.MeshPreviewViewModel _vm;

        public MeshPreviewWindowShell(ulong sessionId, EditorTab tab, ViewModels.MeshPreviewViewModel vm)
        {
            SessionId = sessionId;
            _tab = tab;
            _vm = vm;
            _tab.Closed += () => Closed?.Invoke();
        }

        public ulong SessionId { get; }

        /// <summary>埋め込み先(View の AttachHost で VM が捕捉済み)。</summary>
        public ZenEditor.UI.ExternalHwndHost? Host => _vm.Host;

        public event Action? Closed;
        public void Activate() => _tab.Activate();
        public void Close() => _tab.Close();
    }
}
