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
        private readonly object _detailVm;
        private readonly object _logVm;
        private readonly object _historyVm;
        private readonly object _componentHierarchyVm;

        public DockFactory(object outlinerVm, object contentBrowserVm, object detailVm, object logVm, object historyVm, object componentHierarchyVm)
        {
            _outlinerVm = outlinerVm;
            _contentBrowserVm = contentBrowserVm;
            _detailVm = detailVm;
            _logVm = logVm;
            _historyVm = historyVm;
            _componentHierarchyVm = componentHierarchyVm;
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
                Proportion = 0.2,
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

            var logPanel = new LogPanelTool(_logVm)
            {
                Id = "OutputLog",
                Title = "Output Log",
                CanClose = false,
            };

            var historyPanel = new HistoryPanelTool(_historyVm)
            {
                Id = "History",
                Title = "History",
                CanClose = false,
            };

            // 下段は Content Browser / Output Log / History をタブで並べる(UE 風)。
            var contentBrowserDock = new ToolDock
            {
                Id = "ContentBrowserDock",
                Proportion = 0.28,
                VisibleDockables = CreateList<IDockable>(contentBrowser, logPanel, historyPanel),
                ActiveDockable = contentBrowser,
            };

            var detail = new DetailPanelTool(_detailVm)
            {
                Id = "DetailPanel",
                Title = "Details",
                CanClose = false,
            };

            var componentHierarchy = new ComponentHierarchyTool(_componentHierarchyVm)
            {
                Id = "Components",
                Title = "Components",
                CanClose = false,
            };

            // 右段は縦分割: 上=Components(選択エンティティのコンポーネント階層) / 下=Details(該当プロパティ)。
            // UE の「コンポーネントツリー上・詳細下」レイアウト。上だけ Proportion を与え、下は残りを占める
            // (両方に明示すると ProportionalStackPanel で潰れることがあるため、片側のみ指定)。
            var componentsDock = new ToolDock
            {
                Id = "ComponentsDock",
                Proportion = 0.35,
                VisibleDockables = CreateList<IDockable>(componentHierarchy),
                ActiveDockable = componentHierarchy,
            };

            var detailDock = new ToolDock
            {
                Id = "DetailDock",
                VisibleDockables = CreateList<IDockable>(detail),
                ActiveDockable = detail,
            };

            var rightColumn = new ProportionalDock
            {
                Id = "RightColumn",
                Orientation = Orientation.Vertical,
                Proportion = 0.25,
                VisibleDockables = CreateList<IDockable>(
                    componentsDock,
                    new ProportionalDockSplitter(),
                    detailDock),
            };

            // 上段中央: 左=Outliner / 中央=Viewport(横並び)。Details/Components はここに含めず、
            // 右カラムを別に全高で置く(下段の ContentBrowser に Details の下を奪われないように)。
            var topRow = new ProportionalDock
            {
                Id = "TopRow",
                Orientation = Orientation.Horizontal,
                VisibleDockables = CreateList<IDockable>(
                    leftDock,
                    new ProportionalDockSplitter(),
                    viewportDock),
            };

            // 左中央カラム(縦分割): 上=Outliner+Viewport / 下=ContentBrowser。
            // ContentBrowser はこのカラムの幅にだけ広がる(全幅専有をやめる)。
            var leftCenterColumn = new ProportionalDock
            {
                Id = "LeftCenterColumn",
                Orientation = Orientation.Vertical,
                VisibleDockables = CreateList<IDockable>(
                    topRow,
                    new ProportionalDockSplitter(),
                    contentBrowserDock),
            };

            // 全体: 左中央カラム / 右=Components+Details カラム(横並び)。
            // 右カラムを全高にすることで Details がウィンドウ最下部まで伸びる(ContentBrowser に潰されない)。
            // ネイティブホストのビューポートは topRow→viewportDock 内に閉じたままなので影響なし。
            var mainLayout = new ProportionalDock
            {
                Id = "MainLayout",
                Orientation = Orientation.Horizontal,
                VisibleDockables = CreateList<IDockable>(
                    leftCenterColumn,
                    new ProportionalDockSplitter(),
                    rightColumn),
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
