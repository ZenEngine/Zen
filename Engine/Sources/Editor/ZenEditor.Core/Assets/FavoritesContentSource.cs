using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// お気に入りを「仮想フォルダ」として供給する content source。ルートは仮想ノード <see cref="RootPath"/>。
    /// 中身は <see cref="FavoritesStore"/> の参照を <see cref="IContentStore"/> で解決したもの(実体は実フォルダ/アセット)。
    /// </summary>
    public sealed class FavoritesContentSource : IContentSource
    {
        /// <summary>お気に入り仮想ルートの場所キー(実パスと衝突しないスキーム)。</summary>
        public const string RootPath = "fav:";

        private readonly FavoritesStore _store;
        private readonly IContentStore _content;
        private readonly IAssetRegistry _registry;

        public FavoritesContentSource(FavoritesStore store, IContentStore content, IAssetRegistry registry)
        {
            _store = store;
            _content = content;
            _registry = registry;
            // お気に入りは仮想フォルダ全体に影響し得る(どの実フォルダとも対応しない)ため範囲不明で通知。
            _store.Changed += () => Changed?.Invoke(null);
        }

        public event Action<string?>? Changed;

        public IReadOnlyList<ContentItem> Roots =>
            new[] { new ContentItem("Favorites", RootPath, ContentItemKind.VirtualFolder) };

        public bool Owns(string path) => path == RootPath;

        public IReadOnlyList<ContentItem> GetFolders(string path) =>
            path == RootPath ? Resolve(foldersOnly: true) : Array.Empty<ContentItem>();

        public IReadOnlyList<ContentItem> GetItems(string path) =>
            path == RootPath ? Resolve(foldersOnly: false) : Array.Empty<ContentItem>();

        private IReadOnlyList<ContentItem> Resolve(bool foldersOnly)
        {
            var list = new List<ContentItem>();
            foreach (string p in _store.Paths)
            {
                bool isFolder = _content.FolderExists(p);
                if (foldersOnly && !isFolder)
                {
                    continue;
                }
                // 参照先(実パス)を Path に持たせるので、クリックすると実フォルダ/アセットへ辿れる。
                if (isFolder)
                {
                    list.Add(new ContentItem(PathHelper.GetShortName(p), p, ContentItemKind.Folder));
                }
                else
                {
                    // 通常グリッド(FileSystemContentSource.Asset)と同様に型ID/AssetId を埋める。
                    // これが無いと ActivateItemAsync が型解決/ロードできず、ダブルクリックしても開かない。
                    _registry.TryGetAsset(p, out AssetRecord record);
                    list.Add(new ContentItem(PathHelper.GetShortName(p), p, ContentItemKind.Asset,
                        p, record.TypeId, record.AssetId));
                }
            }
            return list;
        }
    }
}
