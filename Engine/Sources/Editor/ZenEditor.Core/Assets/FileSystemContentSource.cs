using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 実ファイルシステムを裏にする content source。ツリー列挙/監視は <see cref="IContentStore"/>、
    /// アセットのメタ(id/型)は <see cref="IAssetRegistry"/> から取る。
    /// </summary>
    public sealed class FileSystemContentSource : IContentSource, IDisposable
    {
        private readonly IContentStore _content;
        private readonly IAssetRegistry _registry;
        private readonly IReadOnlyList<PathPair> _roots;

        public FileSystemContentSource(IContentStore content, IAssetRegistry registry, IContentMount mount)
        {
            _content = content;
            _registry = registry;
            _roots = mount.Roots;
            _content.OnFileLoaded += RaiseChanged;
        }

        public event Action<string?>? Changed;

        private void RaiseChanged(string? affectedFolder) => Changed?.Invoke(affectedFolder);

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
            _content.EnumerateSubPaths(path).Select(Folder).ToList();

        public IReadOnlyList<ContentItem> GetItems(string path)
        {
            var list = _content.EnumerateSubPaths(path).Select(Folder).ToList();
            // コンテンツブラウザには独自アセット(.znasset)と C# スクリプト(.cs=生ソース、/Scripts マウント)を
            // 出す。その他の生ファイルは表示しない。
            list.AddRange(_content.EnumerateFiles(path)
                .Where(f => f.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                    || f.EndsWith(".cs", StringComparison.OrdinalIgnoreCase))
                .Select(Asset));
            return list;
        }

        private static ContentItem Folder(string virtualPath) =>
            new(PathHelper.GetShortName(virtualPath), virtualPath, ContentItemKind.Folder);

        private ContentItem Asset(string virtualPath)
        {
            // 型 ID / AssetId は走査済みレジストリがメモリに保持(ディスク再読みなし)。
            _registry.TryGetAsset(virtualPath, out AssetRecord record);
            return new(PathHelper.GetShortName(virtualPath), virtualPath, ContentItemKind.Asset,
                virtualPath, record.TypeId, record.AssetId);
        }

        public void Dispose() => _content.OnFileLoaded -= RaiseChanged;
    }
}
