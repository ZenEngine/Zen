using System.Collections.Generic;
using Dock.Model.Core;
using Dock.Model.Controls;
using Dock.Model.Mvvm;
using Dock.Model.Mvvm.Controls;

namespace ZenEditor.App.Docking
{
    public sealed class DockFactory : Factory
    {
        private readonly object _outlinerVm;
        private readonly object _contentBrowserVm;

        public DockFactory(object outlinerVm, object contentBrowserVm)
        {
            _outlinerVm = outlinerVm;
            _contentBrowserVm = contentBrowserVm;
        }

        public override IRootDock CreateLayout()
        {
            var outliner = new OutlinerTool(_outlinerVm)
            {
                Id = "Outliner",
                Title = "Outliner",
                CanClose = false,
            };

            var contentBrowser = new ContentBrowserTool(_contentBrowserVm)
            {
                Id = "ContentBrowser",
                Title = "Content Browser",
                CanClose = false,
            };

            var viewport = new ViewportTool
            {
                Id = "Viewport",
                Title = "Viewport",
                CanClose = false,
            };

            var leftDock = new ToolDock
            {
                Id = "LeftDock",
                VisibleDockables = CreateList<IDockable>(outliner),
                ActiveDockable = outliner,
            };

            // ネイティブホストを含むビューポートは Proportion を設定せず残りを占めさせる
            // （明示 Proportion を与えると ProportionalStackPanel 上で兄弟が潰れるため）。
            var viewportDock = new ToolDock
            {
                Id = "ViewportDock",
                VisibleDockables = CreateList<IDockable>(viewport),
                ActiveDockable = viewport,
            };

            var contentBrowserDock = new ToolDock
            {
                Id = "ContentBrowserDock",
                VisibleDockables = CreateList<IDockable>(contentBrowser),
                ActiveDockable = contentBrowser,
            };

            // 中央列: 上=ビューポート / 下=コンテンツブラウザ
            var centerColumn = new ProportionalDock
            {
                Id = "CenterColumn",
                Orientation = Orientation.Vertical,
                VisibleDockables = CreateList<IDockable>(
                    viewportDock,
                    new ProportionalDockSplitter(),
                    contentBrowserDock),
            };

            // 全体: 左=Outliner / 中央列（ユーザーは自由に再ドック可能）
            var mainLayout = new ProportionalDock
            {
                Id = "MainLayout",
                Orientation = Orientation.Horizontal,
                VisibleDockables = CreateList<IDockable>(
                    leftDock,
                    new ProportionalDockSplitter(),
                    centerColumn),
            };

            var root = CreateRootDock();
            root.Id = "Root";
            root.Title = "Root";
            root.VisibleDockables = CreateList<IDockable>(mainLayout);
            root.ActiveDockable = mainLayout;
            root.DefaultDockable = mainLayout;

            // RootDock テンプレートの PART_PinnedDockGrid は IsVisible を !PinnedDock.IsEmpty に
            // バインドする。何もピン留めしていない初期状態では PinnedDock が null となり、
            // 否定演算で「Value is null」バインド警告が出る。空(IsEmpty=true)のピンドックを
            // 与えて警告を防ぐ（実際にピン留めすると Dock 側がここを差し替える）。
            root.LeftPinnedDockables ??= CreateList<IDockable>();
            root.RightPinnedDockables ??= CreateList<IDockable>();
            root.TopPinnedDockables ??= CreateList<IDockable>();
            root.BottomPinnedDockables ??= CreateList<IDockable>();
            root.PinnedDock = new ToolDock
            {
                Id = "RootPinnedDock",
                Alignment = Alignment.Left,
                VisibleDockables = CreateList<IDockable>(),
                IsEmpty = true,
            };

            return root;
        }

        public override void InitLayout(IDockable layout)
        {
            DockableLocator = new Dictionary<string, System.Func<IDockable?>>();
            // フローティング(ドラッグで外に出す)用のホストウィンドウ生成。
            HostWindowLocator = new Dictionary<string, System.Func<IHostWindow?>>
            {
                [nameof(IDockWindow)] = () => new Dock.Avalonia.Controls.HostWindow(),
            };
            base.InitLayout(layout);
        }
    }
}
