namespace ZenEditor.ContentsBrowser.ViewModels
{
    /// <summary>パンくず1区切り（クリックでそのフォルダへ移動）。</summary>
    public sealed class BreadcrumbSegment
    {
        public string Label { get; }
        public string Path { get; }

        public BreadcrumbSegment(string label, string path)
        {
            Label = label;
            Path = path;
        }
    }
}
