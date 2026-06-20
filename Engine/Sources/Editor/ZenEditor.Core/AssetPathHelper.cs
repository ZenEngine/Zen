
using System;
using System.IO;
using System.Text;

namespace ZenEditor.Core
{
    public static class AssetPathHelper
    {
        public static string GetShortName(string longName)
        {
            int indexOfLastSlash = longName.LastIndexOf('/');
            return longName.Substring(indexOfLastSlash + 1);
        }

        /// <summary>
        /// 仮想アセットパス("/Assets/Foo") を実ファイルパスへ変換する。
        /// セキュリティ: ルート境界で一致を判定し(/Assets が /AssetsX を拾わない)、
        /// 解決後の実パスがコンテンツルート配下に収まることを検証する(".." 等の脱出を拒否)。
        /// </summary>
        public static bool TryGetAssetPathToFilePath(string assetPath, out string result)
        {
            result = string.Empty;
            if (string.IsNullOrEmpty(assetPath))
            {
                return false;
            }

            foreach (var pair in LongPackagePathsSingleton.Instance.ContentRootToPath)
            {
                if (!TryGetRootRelative(assetPath, pair.RootPath, out string relative))
                {
                    continue;
                }

                string candidate = pair.ContentPath + relative;

                // ルートには一致した。解決後パスが範囲内なら採用、範囲外(.. 脱出など)なら拒否。
                if (IsUnderContentRoot(pair.ContentPath, candidate))
                {
                    result = candidate;
                    return true;
                }
                return false;
            }
            return false;
        }

        /// <summary>
        /// assetPath が rootPath 自身、または rootPath 配下("/Assets/...") のとき、
        /// 先頭の余り(従来挙動どおり先頭 '/' を含む)を返す。境界一致なので /AssetsX は拾わない。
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

        /// <summary>
        /// candidate を正規化し、contentRoot 配下(自身を含む)に収まるかを判定する純関数。
        /// ".." 等で解決後にルート外へ出る場合は false。
        /// </summary>
        public static bool IsUnderContentRoot(string contentRoot, string candidate)
        {
            try
            {
                string root = Path.GetFullPath(contentRoot);
                string resolved = Path.GetFullPath(candidate);
                string rootWithSep = root.EndsWith(Path.DirectorySeparatorChar)
                    ? root
                    : root + Path.DirectorySeparatorChar;

                return string.Equals(resolved, root, StringComparison.OrdinalIgnoreCase)
                    || resolved.StartsWith(rootWithSep, StringComparison.OrdinalIgnoreCase);
            }
            catch (Exception ex) when (ex is ArgumentException or PathTooLongException or NotSupportedException)
            {
                return false; // 不正なパス文字など → 拒否
            }
        }

        public static bool TryGetFilePathToAssetPath(string path, out string result)
        {
            StringBuilder stringBuilder = new StringBuilder();

            foreach (var pair in LongPackagePathsSingleton.Instance.ContentRootToPath)
            {
                if (path.StartsWith(pair.ContentPath))
                {
                    ReadOnlySpan<char> span = path.AsSpan();
                    stringBuilder.Append(pair.RootPath);
                    stringBuilder.Append(span.Slice(pair.ContentPath.Length));
                    result = stringBuilder.ToString();
                    return true;
                }
            }
            result = string.Empty;
            return false;
        }
    }
}
