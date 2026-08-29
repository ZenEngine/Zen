namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>パンくず1区切り（クリックでそのフォルダへ移動、› で子フォルダ一覧）。</summary>
    public sealed class BreadcrumbSegment
    {
        public string Label { get; }
        public string Path { get; }

        /// <summary>末尾(現在フォルダ)か。強調表示に使う。</summary>
        public bool IsCurrent { get; }

        /// <summary>子フォルダを持つか(› ドロップダウンの有効/無効)。</summary>
        public bool HasChildren { get; }

        /// <summary>ドロップダウン内の項目用: 現在パスの経路上にあるフォルダか(太字表示)。</summary>
        public bool IsOnCurrentPath { get; }

        public BreadcrumbSegment(string label, string path, bool isCurrent = false, bool hasChildren = false, bool isOnCurrentPath = false)
        {
            Label = label;
            Path = path;
            IsCurrent = isCurrent;
            HasChildren = hasChildren;
            IsOnCurrentPath = isOnCurrentPath;
        }
    }
}
