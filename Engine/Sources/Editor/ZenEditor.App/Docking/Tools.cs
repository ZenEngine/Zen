using System;
using Dock.Model.Mvvm.Controls;

namespace ZenEditor.App.Docking
{
    /// <summary>
    /// ドッキング可能なツールパネルの基底。実際の表示内容（ContentViewModel）を保持し、
    /// App.axaml の DataTemplate が型ごとに対応するビューへ解決する。
    /// </summary>
    public abstract class ToolViewModelBase : Tool
    {
        public object ContentViewModel { get; }

        /// <summary>
        /// このツールが所有する寿命(複数開けるペインの VM スコープ)。singleton VM を映すツールは null。
        /// ツールを本当に閉じる(隠すのではなく捨てる)ときと Reset Layout で破棄する。
        /// </summary>
        public IDisposable? OwnedLifetime { get; init; }

        /// <summary>複数開けるペインの 2 個目以降(× で隠さず破棄する。Window メニューからの復帰対象でもない)。</summary>
        public bool IsExtraPane { get; init; }

        protected ToolViewModelBase(object contentViewModel)
        {
            ContentViewModel = contentViewModel;
        }

        /// <summary>所有する寿命を破棄する(冪等)。</summary>
        public void DisposeOwned() => OwnedLifetime?.Dispose();
    }

    public sealed class OutlinerTool : ToolViewModelBase
    {
        public OutlinerTool(object contentViewModel) : base(contentViewModel) { }
    }

    public sealed class ContentBrowserTool : ToolViewModelBase
    {
        public ContentBrowserTool(object contentViewModel) : base(contentViewModel) { }
    }

    public sealed class DetailPanelTool : ToolViewModelBase
    {
        public DetailPanelTool(object contentViewModel) : base(contentViewModel) { }
    }

    public sealed class LogPanelTool : ToolViewModelBase
    {
        public LogPanelTool(object contentViewModel) : base(contentViewModel) { }
    }

    public sealed class HistoryPanelTool : ToolViewModelBase
    {
        public HistoryPanelTool(object contentViewModel) : base(contentViewModel) { }
    }

    /// <summary>地形ツール(ProceduralLandscape.md §8.2 (g))。</summary>
    public sealed class TerrainToolPanelTool : ToolViewModelBase
    {
        public TerrainToolPanelTool(object contentViewModel) : base(contentViewModel) { }
    }

    /// <summary>中央のビューポート（埋め込みランタイム）。</summary>
    public sealed class ViewportTool : ToolViewModelBase
    {
        public ViewportTool(object contentViewModel) : base(contentViewModel) { }
    }
}
