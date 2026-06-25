using System;
using System.Collections.Generic;
using ZenEditor.Core;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 既定の <see cref="IContentMount"/>。起動時(ホスト= App/CLI)に決まったルート表を保持する不変サービス。
    /// 純粋なパス文字列ユーティリティ(<see cref="PathHelper.IsUnderContentRoot"/>)を借りて解決する。
    /// </summary>
    public sealed class ContentMount : IContentMount
    {
        private readonly List<PathPair> _roots;

        public ContentMount(IEnumerable<PathPair> roots) => _roots = new List<PathPair>(roots);

        public IReadOnlyList<PathPair> Roots => _roots;

        public bool TryResolve(string virtualPath, out string filePath)
        {
            filePath = string.Empty;
            if (string.IsNullOrEmpty(virtualPath))
            {
                return false;
            }

            foreach (PathPair pair in _roots)
            {
                if (!TryGetRootRelative(virtualPath, pair.RootPath, out string relative))
                {
                    continue;
                }

                string candidate = pair.ContentPath + relative;

                // ルートには一致した。解決後パスが範囲内なら採用、範囲外(.. 脱出など)なら拒否。
                if (PathHelper.IsUnderContentRoot(pair.ContentPath, candidate))
                {
                    filePath = candidate;
                    return true;
                }
                return false;
            }
            return false;
        }

        /// <summary>
        /// assetPath が rootPath 自身、または rootPath 配下("/Game/...") のとき、
        /// 先頭の余り(先頭 '/' を含む)を返す。境界一致なので /GameX は拾わない。
        /// </summary>
        private static bool TryGetRootRelative(string assetPath, string rootPath, out string relative)
        {
            relative = string.Empty;
            if (assetPath.Equals(rootPath, StringComparison.Ordinal))
            {
                return true; // ルート自身
            }
            string prefix = rootPath.EndsWith('/') ? rootPath : rootPath + "/";
            if (assetPath.StartsWith(prefix, StringComparison.Ordinal))
            {
                relative = assetPath.Substring(rootPath.Length);
                return true;
            }
            return false;
        }
    }
}
