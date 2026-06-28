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

        protected ToolViewModelBase(object contentViewModel)
        {
            ContentViewModel = contentViewModel;
        }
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

    public sealed class ComponentHierarchyTool : ToolViewModelBase
    {
        public ComponentHierarchyTool(object contentViewModel) : base(contentViewModel) { }
    }

    /// <summary>中央のビューポート（埋め込みランタイム）。</summary>
    public sealed class ViewportTool : Tool
    {
    }
}
