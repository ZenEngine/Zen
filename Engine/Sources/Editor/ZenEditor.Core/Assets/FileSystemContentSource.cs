using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>実ファイルシステム(<see cref="IAssetRegistry"/> の索引)を裏にする content source。</summary>
    public sealed class FileSystemContentSource : IContentSource, IDisposable
    {
        private readonly IAssetRegistry _registry;
        private readonly IReadOnlyList<PathPair> _roots;

        public FileSystemContentSource(IAssetRegistry registry, IReadOnlyList<PathPair>? roots = null)
        {
            _registry = registry;
            _roots = roots ?? LongPackagePathsSingleton.Instance.ContentRootToPath;
            _registry.OnFileLoaded += RaiseChanged;
        }

        public event Action? Changed;

        private void RaiseChanged() => Changed?.Invoke();

        public IReadOnlyList<ContentItem> Roots =>
            _roots.Select(r => Folder(r.RootPath.TrimEnd('/'))).ToList();

        public bool Owns(string path)
        {
            if (path == "/")
            {
                return true;
            }
            foreach (PathPair r in _roots)
            {
                string rv = r.RootPath.TrimEnd('/');
                if (path == rv || path.StartsWith(rv + "/", StringComparison.Ordinal))
                {
                    return true;
                }
            }
            return false;
        }

        public IReadOnlyList<ContentItem> GetFolders(string path) =>
            _registry.EnumerateSubPaths(path).Select(Folder).ToList();

        public IReadOnlyList<ContentItem> GetItems(string path)
        {
            var list = _registry.EnumerateSubPaths(path).Select(Folder).ToList();
            // コンテンツブラウザには独自アセット(.znasset)のみ出す。生ソース等は表示しない。
            list.AddRange(_registry.EnumerateFiles(path)
                .Where(f => f.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                .Select(Asset));
            return list;
        }

        private static ContentItem Folder(string virtualPath) =>
            new(AssetPathHelper.GetShortName(virtualPath), virtualPath, ContentItemKind.Folder);

        private static ContentItem Asset(string virtualPath) =>
            new(AssetPathHelper.GetShortName(virtualPath), virtualPath, ContentItemKind.Asset, virtualPath,
                AssetTypeProbe.ReadTypeId(virtualPath));

        public void Dispose() => _registry.OnFileLoaded -= RaiseChanged;
    }
}
