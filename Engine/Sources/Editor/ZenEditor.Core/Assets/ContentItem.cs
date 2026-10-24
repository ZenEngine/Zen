using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    public enum ContentItemKind
    {
        /// <summary>実フォルダ。</summary>
        Folder,

        /// <summary>アセット(実ファイル、または将来の VirtualAsset)。</summary>
        Asset,

        /// <summary>仮想フォルダ(お気に入り等。ディスク上に実体は無い)。</summary>
        VirtualFolder,
    }

    /// <summary>
    /// コンテンツブラウザのツリー/グリッドが扱う統一アイテム。識別子は位置=<see cref="Path"/>
    /// (フォルダ/ナビゲーション)。アセット限定のメタは <see cref="TypeId"/>(0=フォルダ)と
    /// <see cref="AssetId"/>(Empty=フォルダ)で、開く/参照などリネーム/移動を跨ぐ用途に使う。
    /// アセット参照は <see cref="AssetPath"/> に実アセットの仮想パスを持つ(お気に入り等)。
    /// </summary>
    public sealed record ContentItem(
        string DisplayName, string Path, ContentItemKind Kind,
        string? AssetPath = null, AssetTypeId TypeId = default, AssetId AssetId = default)
    {
        public bool IsFolder => Kind is ContentItemKind.Folder or ContentItemKind.VirtualFolder;
        public bool IsVirtual => Kind == ContentItemKind.VirtualFolder;
    }

    /// <summary>
    /// コンテンツの「ソース」。左ツリーのルート + 場所ごとの子フォルダ/アイテムを供給する。
    /// 実ファイルシステム・お気に入り(仮想)・将来の Collections/VirtualAsset を同じ口で扱うための seam。
    /// </summary>
    public interface IContentSource
    {
        /// <summary>左ツリー最上位に出すルート(例: "Assets" / "Favorites")。</summary>
        IReadOnlyList<ContentItem> Roots { get; }

        /// <summary>この場所(path)を当ソースが担うか(ルーティング判定)。</summary>
        bool Owns(string path);

        /// <summary>ツリー用: フォルダ子のみ(遅延)。</summary>
        IReadOnlyList<ContentItem> GetFolders(string path);

        /// <summary>グリッド用: フォルダ + アセット。</summary>
        IReadOnlyList<ContentItem> GetItems(string path);

        /// <summary>
        /// 内容が変わったとき(スキャン完了/お気に入り変更/監視増分)。引数は<b>影響を受けた仮想フォルダ</b>
        /// (その場所の <see cref="GetItems"/> 結果が変わった)。<c>null</c> = 範囲不明(全体が変わり得る)。
        /// </summary>
        event Action<string?>? Changed;
    }
}
