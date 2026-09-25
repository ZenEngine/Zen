using System;
using System.Collections.Generic;
using System.Linq;
using Dock.Model.Core;
using Dock.Model.Controls;
using Dock.Model.Mvvm;
using Dock.Model.Mvvm.Controls;
using ZenEditor.UI.Panes;

namespace ZenEditor.App.Docking
{
    public sealed class DockFactory : Factory
    {
        private readonly IPaneFactory<object> _outlinerFactory;
        private readonly IPaneFactory<object> _contentBrowserFactory;
        private readonly object _detailVm;
        private readonly object _logVm;
        private readonly object _historyVm;
        private readonly object _viewportVm;
        private readonly object? _terrainVm;

        // 現在のメインレイアウト(CreateLayout ごとに差し替え)と、ツール id → 既定の居場所(dock id)。
        // ShowTool が「隠れた/浮いたツールをホームへ戻す」ときの行き先。
        private IRootDock? _mainRoot;
        private readonly Dictionary<string, string> _homeDockIds = new();
        private readonly Dictionary<string, ITool> _tools = new();
        // 複数開けるペインの採番(Reset を跨いでも増え続ける。Id の一意性だけが目的)。
        private int _extraOutliners;
        private int _extraContentBrowsers;

        /// <summary>Window メニューに並べるパネル(id, 表示名)。CreateLayout の生成順。</summary>
        public static readonly IReadOnlyList<(string Id, string Title)> PanelIds = new[]
        {
            ("Outliner", "Outliner"),
            ("DetailPanel", "Details"),
            ("ContentBrowser", "Content Browser"),
            ("OutputLog", "Output Log"),
            ("History", "History"),
            ("TerrainTool", "Terrain"),
            ("Viewport", "Viewport"),
        };

        public DockFactory(
            IPaneFactory<object> outlinerFactory,
            IPaneFactory<object> contentBrowserFactory,
            object detailVm, object logVm, object historyVm, object viewportVm, object? terrainVm = null)
        {
            _terrainVm = terrainVm;
            _outlinerFactory = outlinerFactory;
            _contentBrowserFactory = contentBrowserFactory;
            _detailVm = detailVm;
            _logVm = logVm;
            _historyVm = historyVm;
            _viewportVm = viewportVm;
            // × で閉じたツールは破棄せず HiddenDockables へ退避(UE/Unity 同様「閉じる=隠す」)。
            // Window メニュー(ShowTool)から復帰できる。
            HideToolsOnClose = true;
        }

        /// <summary>複数ペイン化されたパネルの Tool を lease 付きで作る(1 個目 = 隠す運用、2 個目以降 = 閉じたら破棄)。</summary>
        private static T CreateOwnedTool<T>(IPaneFactory<object> factory, System.Func<object, IDisposable, bool, T> ctor, bool extra)
            where T : ToolViewModelBase
        {
            PaneLease<object> lease = factory.Create();
            return ctor(lease.Value, lease, extra);
        }

        private static OutlinerTool NewOutlinerTool(object vm, IDisposable lease, bool extra) =>
            new(vm) { OwnedLifetime = lease, IsExtraPane = extra };

        private static ContentBrowserTool NewContentBrowserTool(object vm, IDisposable lease, bool extra) =>
            new(vm) { OwnedLifetime = lease, IsExtraPane = extra };

        public override IRootDock CreateLayout()
        {
            OutlinerTool outliner = CreateOwnedTool(_outlinerFactory, NewOutlinerTool, extra: false);
            outliner.Id = "Outliner";
            outliner.Title = "Outliner";
            outliner.CanClose = true;

            ContentBrowserTool contentBrowser = CreateOwnedTool(_contentBrowserFactory, NewContentBrowserTool, extra: false);
            contentBrowser.Id = "ContentBrowser";
            contentBrowser.Title = "Content Browser";
            contentBrowser.CanClose = true;

            var viewport = new ViewportTool(_viewportVm)
            {
                Id = "Viewport",
                Title = "Viewport",
                CanClose = true,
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
                CanClose = true,
            };

            var historyPanel = new HistoryPanelTool(_historyVm)
            {
                Id = "History",
                Title = "History",
                CanClose = true,
            };

            // 下段は Content Browser / Output Log / History をタブで並べる。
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
                CanClose = true,
            };

            // Terrain パネルは Details の隣のタブ(地形モードに入ると前に出る)。VM が無い構成(テスト)では作らない。
            TerrainToolPanelTool? terrainPanel = _terrainVm != null
                ? new TerrainToolPanelTool(_terrainVm) { Id = "TerrainTool", Title = "Terrain", CanClose = true }
                : null;
            var detailDock = new ToolDock
            {
                Id = "DetailDock",
                VisibleDockables = terrainPanel != null ? CreateList<IDockable>(detail, terrainPanel) : CreateList<IDockable>(detail),
                ActiveDockable = detail,
            };

            var rightColumn = new ProportionalDock
            {
                Id = "RightColumn",
                Orientation = Orientation.Vertical,
                Proportion = 0.25,
                VisibleDockables = CreateList<IDockable>(detailDock),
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

            // ホーム(既定の居場所)を記録。ShowTool の復帰先。
            _tools.Clear();
            _homeDockIds.Clear();
            foreach ((ITool tool, string home) in new[]
            {
                ((ITool)outliner, "LeftDock"), (contentBrowser, "ContentBrowserDock"), (logPanel, "ContentBrowserDock"),
                (historyPanel, "ContentBrowserDock"), (detail, "DetailDock"), (viewport, "ViewportDock"),
            })
            {
                _tools[tool.Id] = tool;
                _homeDockIds[tool.Id] = home;
            }
            if (terrainPanel != null)
            {
                _tools[terrainPanel.Id] = terrainPanel;
                _homeDockIds[terrainPanel.Id] = "DetailDock";
            }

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
            _mainRoot = root;
            root.PinnedDock = new ToolDock
            {
                Id = "RootPinnedDock",
                Alignment = Alignment.Left,
                VisibleDockables = CreateList<IDockable>(),
                IsEmpty = true,
            };

            return root;
        }

        /// <summary>
        /// パネルを表示する(Window メニューの実体)。状態別に:
        /// 隠れている(× で閉じた)= HiddenDockables から外してホームへ戻す /
        /// 浮いている(別ウィンドウ)= ホームへ戻して窓を閉じる(ドラッグでの再ドックに頼らない確実な経路)/
        /// メインに見えている = アクティブ化するだけ。
        /// ホーム dock が既に潰れて無いときは、メインレイアウトの左へ新しい ToolDock を割って入れる。
        /// </summary>
        public void ShowTool(string toolId)
        {
            if (_mainRoot == null || !_tools.TryGetValue(toolId, out ITool? tool))
            {
                return;
            }

            IRootDock? owningRoot = FindRoot(tool, _ => true);
            bool hidden = owningRoot?.HiddenDockables?.Contains(tool) == true;
            bool floating = owningRoot != null && owningRoot != _mainRoot && !hidden;

            if (!hidden && !floating)
            {
                if (tool.Owner is IDock)
                {
                    SetActiveDockable(tool);
                    if (tool.Owner is IDock ownerDock)
                    {
                        SetFocusedDockable(ownerDock, tool);
                    }
                }
                return;
            }

            if (hidden)
            {
                // RestoreDockable は OriginalOwner(閉じた時点の dock=浮き窓の dock かもしれない)へ戻すので使わない。
                owningRoot!.HiddenDockables!.Remove(tool);
                tool.OriginalOwner = null;
                tool.Owner = null;
            }
            else
            {
                // 浮き窓から外す(dock が空になれば collapse で消える)。窓は最後に閉じる。
                if (tool.Owner is IDock floatingDock)
                {
                    RemoveDockable(tool, collapse: true);
                }
            }

            IDock home = FindHomeDock(toolId);
            AddDockable(home, tool);
            SetActiveDockable(tool);
            SetFocusedDockable(home, tool);

            if (floating && owningRoot!.Window != null)
            {
                bool empty = owningRoot.VisibleDockables == null
                    || owningRoot.VisibleDockables.All(d => d is IDock { VisibleDockables: null or { Count: 0 } });
                if (empty)
                {
                    RemoveWindow(owningRoot.Window);
                }
            }
        }

        /// <summary>
        /// Outliner / Content Browser の追加ペインを開く。1 個目が今いる dock(ドラッグで移動済みでも隣)にタブとして
        /// 加えてアクティブ化する。1 個目が隠れている/浮いているときはホーム dock。
        /// </summary>
        public ToolViewModelBase? OpenExtraPane(string kind)
        {
            if (_mainRoot == null)
            {
                return null;
            }
            ToolViewModelBase tool;
            string primaryId;
            switch (kind)
            {
                case "Outliner":
                    tool = CreateOwnedTool(_outlinerFactory, NewOutlinerTool, extra: true);
                    tool.Id = $"Outliner#{++_extraOutliners + 1}";
                    tool.Title = $"Outliner {_extraOutliners + 1}";
                    primaryId = "Outliner";
                    break;
                case "ContentBrowser":
                    tool = CreateOwnedTool(_contentBrowserFactory, NewContentBrowserTool, extra: true);
                    tool.Id = $"ContentBrowser#{++_extraContentBrowsers + 1}";
                    tool.Title = $"Content Browser {_extraContentBrowsers + 1}";
                    primaryId = "ContentBrowser";
                    break;
                default:
                    return null;
            }
            tool.CanClose = true;

            IDock target;
            if (_tools.TryGetValue(primaryId, out ITool? primary)
                && primary.Owner is IDock primaryDock
                && FindRoot(primary, _ => true) == _mainRoot
                && _mainRoot.HiddenDockables?.Contains(primary) != true)
            {
                target = primaryDock;
            }
            else
            {
                target = FindHomeDock(primaryId);
            }
            AddDockable(target, tool);
            SetActiveDockable(tool);
            SetFocusedDockable(target, tool);
            return tool;
        }

        /// <summary>
        /// 追加ペイン(<see cref="ToolViewModelBase.IsExtraPane"/>)は「閉じる=隠す」ではなく本当に捨てる
        /// (lease 破棄 → VM の購読解除)。1 個目と singleton パネルは従来どおり HiddenDockables へ退避。
        /// </summary>
        public override void CloseDockable(IDockable dockable)
        {
            if (dockable is ToolViewModelBase { IsExtraPane: true } extra)
            {
                if (!extra.OnClose())
                {
                    return;
                }
                IRootDock? owningRoot = FindRoot(extra, _ => true);
                RemoveDockable(extra, collapse: true);
                extra.DisposeOwned();
                OnDockableClosed(extra);
                // 浮き窓が空になったら窓も閉じる。
                if (owningRoot != null && owningRoot != _mainRoot && owningRoot.Window != null
                    && (owningRoot.VisibleDockables == null
                        || owningRoot.VisibleDockables.All(d => d is IDock { VisibleDockables: null or { Count: 0 } })))
                {
                    RemoveWindow(owningRoot.Window);
                }
                return;
            }
            base.CloseDockable(dockable);
        }

        /// <summary>
        /// レイアウト全体(メイン + 浮き窓 + 隠し + ピン留め)から、寿命を所有するツールを重複なく集めて破棄する。
        /// Reset Layout の前に呼ぶ。singleton VM を映すツールは OwnedLifetime が null なので触らない。
        /// </summary>
        public static void DisposeOwnedPanes(IRootDock root)
        {
            var seen = new HashSet<IDockable>(ReferenceEqualityComparer.Instance);
            foreach (IDockable d in WalkEverything(root))
            {
                if (seen.Add(d) && d is ToolViewModelBase tool)
                {
                    tool.DisposeOwned();
                }
            }
        }

        /// <summary>レイアウトに属する全 dockable(可視ツリー・浮き窓・隠し・ピン留め)。</summary>
        internal static IEnumerable<IDockable> WalkEverything(IRootDock root)
        {
            foreach (IDockable d in Walk(root)) { yield return d; }
            foreach (IDockable d in root.HiddenDockables ?? Enumerable.Empty<IDockable>()) { yield return d; }
            foreach (IList<IDockable>? pinned in new[] { root.LeftPinnedDockables, root.RightPinnedDockables, root.TopPinnedDockables, root.BottomPinnedDockables })
            {
                foreach (IDockable d in pinned ?? (IList<IDockable>)System.Array.Empty<IDockable>()) { yield return d; }
            }
            if (root.PinnedDock != null)
            {
                foreach (IDockable d in Walk(root.PinnedDock)) { yield return d; }
            }
            if (root.Windows != null)
            {
                foreach (IDockWindow w in root.Windows.ToArray())
                {
                    if (w.Layout != null)
                    {
                        foreach (IDockable d in WalkEverything(w.Layout)) { yield return d; }
                    }
                }
            }
        }

        /// <summary>浮き窓を全て閉じる(Reset Layout 前。中身は <see cref="DisposeOwnedPanes"/> 側で回収済みであること)。</summary>
        public void CloseFloatingWindows(IRootDock root)
        {
            if (root.Windows == null)
            {
                return;
            }
            foreach (IDockWindow w in root.Windows.ToArray())
            {
                RemoveWindow(w);
            }
        }

        /// <summary>メイン側のホーム dock を探す。無ければメインレイアウトの左に新しい ToolDock を割って作る。</summary>
        private IDock FindHomeDock(string toolId)
        {
            string homeId = _homeDockIds.TryGetValue(toolId, out string? h) ? h : "LeftDock";
            IDock? found = Walk(_mainRoot!).OfType<IToolDock>().FirstOrDefault(d => d.Id == homeId);
            if (found != null)
            {
                return found;
            }
            var dock = new ToolDock
            {
                Id = homeId,
                VisibleDockables = CreateList<IDockable>(),
                Proportion = 0.2,
            };
            if (_mainRoot!.ActiveDockable is IDock mainLayout)
            {
                SplitToDock(mainLayout, dock, DockOperation.Left);
            }
            else
            {
                AddDockable(_mainRoot, dock);
            }
            return dock;
        }

        private static IEnumerable<IDockable> Walk(IDockable d)
        {
            yield return d;
            if (d is IDock dock && dock.VisibleDockables != null)
            {
                foreach (IDockable c in dock.VisibleDockables)
                {
                    foreach (IDockable x in Walk(c)) { yield return x; }
                }
            }
        }

        /// <summary>
        /// ドラッグ分割の結果に明示 Proportion(0.5/0.5)を与える。
        /// Dock 既定は両方 NaN(=自動配分)だが、ProportionalStackPanel は各子ビジュアルに
        /// CollapsedProportion を記憶しており、分割前に単独子だった dock(値 1.0)がそのまま
        /// 再利用されると NaN より優先されて 1.0 を占め、新しい相方は (1-1)/1 = 0 幅になる
        /// (例: Outliner を Details の右へ → Outliner が消える)。モデルから具体値を押し込むと
        /// 添付 Proportion の変更ハンドラが CollapsedProportion を上書きするので、ここで両者に
        /// 明示値を与えて古い記憶を確実に無効化する。回帰テスト=UITests DockSplitRenderTests。
        /// </summary>
        public override IDock CreateSplitLayout(IDock dock, IDockable dockable, DockOperation operation)
        {
            IDock layout = base.CreateSplitLayout(dock, dockable, operation);
            if (layout.VisibleDockables != null)
            {
                foreach (IDockable child in layout.VisibleDockables)
                {
                    if (child is IDock half && child is not IProportionalDockSplitter)
                    {
                        half.Proportion = 0.5;
                    }
                }
            }
            return layout;
        }

        // 浮き窓の移動ドラッグ(メインへ戻すドロップ)の間もネイティブビューポートを隠す(airspace 回避)。
        public override bool OnWindowMoveDragBegin(IDockWindow? window)
        {
            ZenEditor.UI.NativeHostSuppression.Set("HostWindowDrag", true);
            return base.OnWindowMoveDragBegin(window);
        }

        public override void OnWindowMoveDragEnd(IDockWindow? window)
        {
            ZenEditor.UI.NativeHostSuppression.Set("HostWindowDrag", false);
            base.OnWindowMoveDragEnd(window);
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
