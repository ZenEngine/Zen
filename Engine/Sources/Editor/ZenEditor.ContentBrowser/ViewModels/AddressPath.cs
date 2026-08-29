using System;
using System.Collections.Generic;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>アドレスバーに入力された仮想パスの正規化と解決(純ロジック)。</summary>
    public static class AddressPath
    {
        public const string Root = "/";

        /// <summary>
        /// 入力文字列を仮想パス形式に寄せる: <c>\</c>→<c>/</c>、連続 <c>/</c> の圧縮、前後空白と末尾 <c>/</c> の除去、
        /// 先頭 <c>/</c> の補完。空入力はルート。
        /// </summary>
        public static string Normalize(string? input)
        {
            if (string.IsNullOrWhiteSpace(input))
            {
                return Root;
            }
            string s = input.Trim().Replace('\\', '/');
            var parts = s.Split('/', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            return parts.Length == 0 ? Root : "/" + string.Join("/", parts);
        }

        /// <summary>
        /// 正規化済みパスをソースを辿って解決する。各要素は大小文字無視で照合し、実際の名前に寄せて返す。
        /// 最終要素がフォルダでなくアセットなら親フォルダ + アセットパスを返す。
        /// </summary>
        /// <param name="childrenOf">フォルダ→直下フォルダ。<c>"/"</c> にはルート一覧を返すこと。</param>
        /// <param name="itemsOf">フォルダ→直下の全アイテム(アセット判定用)。</param>
        public static AddressResolution? Resolve(
            string normalized,
            Func<string, IReadOnlyList<ContentItem>> childrenOf,
            Func<string, IReadOnlyList<ContentItem>> itemsOf)
        {
            if (normalized == Root)
            {
                return new AddressResolution(Root, null);
            }

            string[] parts = normalized.Split('/', StringSplitOptions.RemoveEmptyEntries);
            string current = Root;
            for (int i = 0; i < parts.Length; i++)
            {
                ContentItem? folder = FindByName(childrenOf(current), parts[i], foldersOnly: true);
                if (folder != null)
                {
                    current = folder.Path;
                    continue;
                }
                // 最終要素だけはアセットでもよい(親へ移動して選択する)。
                if (i == parts.Length - 1)
                {
                    ContentItem? asset = FindByName(itemsOf(current), parts[i], foldersOnly: false);
                    if (asset != null && !asset.IsFolder)
                    {
                        return new AddressResolution(current, asset.AssetPath ?? asset.Path);
                    }
                }
                return null;
            }
            return new AddressResolution(current, null);
        }

        private static ContentItem? FindByName(IReadOnlyList<ContentItem> items, string name, bool foldersOnly)
        {
            ContentItem? exact = null;
            ContentItem? insensitive = null;
            foreach (ContentItem item in items)
            {
                if (foldersOnly && !item.IsFolder)
                {
                    continue;
                }
                string itemName = PathHelper.GetShortName(item.Path);
                if (string.Equals(itemName, name, StringComparison.Ordinal))
                {
                    exact = item;
                    break;
                }
                if (insensitive == null && string.Equals(itemName, name, StringComparison.OrdinalIgnoreCase))
                {
                    insensitive = item;
                }
            }
            return exact ?? insensitive;
        }
    }

    /// <summary>解決結果: 移動先フォルダと、入力がアセットだった場合はそのアセットパス。</summary>
    public sealed record AddressResolution(string FolderPath, string? AssetPath);
}
