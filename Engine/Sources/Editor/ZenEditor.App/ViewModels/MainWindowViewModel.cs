using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Dock.Model.Core;
using Dock.Model.Controls;
using ZenEditor.App.Docking;
using ZenEditor.App.Viewport;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.ViewModels
{
    public partial class MainWindowViewModel : ObservableObject
    {
        public IFactory Factory { get; }

        private readonly ViewportService _viewport;

        [ObservableProperty]
        private IDock? _layout;

        public MainWindowViewModel(
            SceneOutlinerViewModel sceneOutlinerViewModel,
            ContentBrowserViewModel contentBrowserViewModel,
            DetailPanelViewModel detailPanelViewModel,
            ViewportService viewportService)
        {
            _viewport = viewportService;
            Factory = new DockFactory(sceneOutlinerViewModel, contentBrowserViewModel, detailPanelViewModel);
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout);
        }

        /// <summary>シェルフの Play: 埋め込みランタイムを起動。</summary>
        [RelayCommand]
        private void Play() => _viewport.Start();

        /// <summary>シェルフの Stop: 埋め込みランタイムを停止。</summary>
        [RelayCommand]
        private void Stop() => _viewport.Stop();

        /// <summary>シェルフの Save: 現在のシーン/ワールドを保存。
        /// TODO: 実際の保存パイプライン(World アセットへのシリアライズ)に接続する。</summary>
        [RelayCommand]
        private void Save() => System.Diagnostics.Debug.WriteLine("[Shelf] Save (未配線)");

        /// <summary>ドックレイアウトを既定状態に作り直す。</summary>
        public void ResetLayout()
        {
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout!);
        }
    }
}
