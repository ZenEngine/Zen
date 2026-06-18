

using System;

namespace ZenEditor.ContentsBrowser.Models
{
    [Flags]
    public enum ContentBrowserItemTypeFilter : byte
    {
        IncludeNone = 0,
        IncludeFolders = 1 << 0,
        IncludeFiles = 1 << 1,
        IncludeAll = IncludeFolders | IncludeFiles,
    }

    public record ContentBrowserDataFilter
    {
        public ContentBrowserItemTypeFilter ItemTypeFilter = ContentBrowserItemTypeFilter.IncludeAll;

        /// <summary>true の場合、指定パス配下を再帰的に列挙する（ツリー構築用）。</summary>
        public bool Recursive { get; init; } = false;

        public required string Path { get; init; }
    }
}
