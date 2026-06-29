using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Dock.Model.Core;
using Dock.Model.Controls;
using ZenEditor.App.Docking;
using ZenEditor.App.Viewport;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.ViewModels
{
    public partial class MainWindowViewModel : ObservableObject
    {
        public IFactory Factory { get; }

        private readonly ViewportService _viewport;
        private readonly IUndoService _undo;

        [ObservableProperty]
        public partial IDock? Layout { get; set; }

        /// <summary>ランタイム接続状態(シェルフ表示用)。</summary>
        [ObservableProperty]
        public partial bool IsRuntimeConnected { get; set; }

        public string RuntimeStatusText => IsRuntimeConnected ? "Runtime: Connected" : "Runtime: Stopped";

        partial void OnIsRuntimeConnectedChanged(bool value) => OnPropertyChanged(nameof(RuntimeStatusText));

        public MainWindowViewModel(
            SceneOutlinerViewModel sceneOutlinerViewModel,
            ContentBrowserViewModel contentBrowserViewModel,
            DetailPanelViewModel detailPanelViewModel,
            LogPanelViewModel logPanelViewModel,
            HistoryPanelViewModel historyPanelViewModel,
            ComponentHierarchyViewModel componentHierarchyViewModel,
            ViewportService viewportService,
            IUndoService undoService)
        {
            _viewport = viewportService;
            _undo = undoService;
            _undo.Changed += () =>
            {
                UndoCommand.NotifyCanExecuteChanged();
                RedoCommand.NotifyCanExecuteChanged();
            };
            _viewport.StateChanged += () =>
                Dispatcher.UIThread.Post(() => IsRuntimeConnected = _viewport.IsRunning);
            IsRuntimeConnected = _viewport.IsRunning;
            // 具象 DockFactory.CreateLayout() は非 null の IRootDock を返す(IFactory 経由だと nullable 扱い)。
            // 具象ローカルで受けて InitLayout へ渡し、CS8604(null 渡しの可能性)を防ぐ。
            var factory = new DockFactory(sceneOutlinerViewModel, contentBrowserViewModel, detailPanelViewModel, logPanelViewModel, historyPanelViewModel, componentHierarchyViewModel);
            Factory = factory;
            IRootDock layout = factory.CreateLayout();
            Layout = layout;
            factory.InitLayout(layout);
        }

        private bool CanUndo => _undo.CanUndo;
        private bool CanRedo => _undo.CanRedo;

        [RelayCommand(CanExecute = nameof(CanUndo))]
        private void Undo() => _undo.Undo();

        [RelayCommand(CanExecute = nameof(CanRedo))]
        private void Redo() => _undo.Redo();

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
