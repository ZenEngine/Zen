using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 複数の <see cref="IContentSource"/> を集約する。左ツリーのルートは全 source のルートを連結し、
    /// 場所ごとの取得は <see cref="IContentSource.Owns"/> で担当 source へルーティングする。
    /// </summary>
    public sealed class ContentSourceRegistry
    {
        private readonly List<IContentSource> _sources = new();

        /// <summary>いずれかの source が変わった。引数=影響フォルダ(null=範囲不明)。<see cref="IContentSource.Changed"/> を透過。</summary>
        public event Action<string?>? Changed;

        public void Add(IContentSource source)
        {
            _sources.Add(source);
            source.Changed += affectedFolder => Changed?.Invoke(affectedFolder);
        }

        public IReadOnlyList<IContentSource> Sources => _sources;

        /// <summary>左ツリー最上位(全 source のルートを連結)。</summary>
        public IReadOnlyList<ContentItem> Roots => _sources.SelectMany(s => s.Roots).ToList();

        public IReadOnlyList<ContentItem> GetFolders(string path) =>
            Route(path)?.GetFolders(path) ?? Array.Empty<ContentItem>();

        public IReadOnlyList<ContentItem> GetItems(string path) =>
            Route(path)?.GetItems(path) ?? Array.Empty<ContentItem>();

        /// <summary>子フォルダを持つか(ツリーの展開アイコン要否。1 階層だけ見る軽い判定)。</summary>
        public bool HasChildren(string path) => GetFolders(path).Count > 0;

        /// <summary>この場所が仮想(実フォルダでない)か。新規フォルダ作成等の可否判定に使う。</summary>
        public bool IsVirtual(string path) => Route(path) is FavoritesContentSource;

        private IContentSource? Route(string path) => _sources.FirstOrDefault(s => s.Owns(path));
    }
}
