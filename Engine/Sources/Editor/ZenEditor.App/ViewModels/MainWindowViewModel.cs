using CommunityToolkit.Mvvm.ComponentModel;
using Dock.Model.Core;
using Dock.Model.Controls;
using ZenEditor.App.Docking;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.ViewModels
{
    public partial class MainWindowViewModel : ObservableObject
    {
        public IFactory Factory { get; }

        [ObservableProperty]
        private IDock? _layout;

        public MainWindowViewModel(
            SceneOutlinerViewModel sceneOutlinerViewModel,
            ContentBrowserViewModel contentBrowserViewModel)
        {
            Factory = new DockFactory(sceneOutlinerViewModel, contentBrowserViewModel);
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout);
        }

        /// <summary>ドックレイアウトを既定状態に作り直す。</summary>
        public void ResetLayout()
        {
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout!);
        }
    }
}
