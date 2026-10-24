using System;
using System.IO;

namespace ZenEditor.Core
{
    /// <summary>
    /// パス文字列の<b>純粋・無状態</b>ユーティリティ(正規化/結合/末尾セグメント/ルート内包判定)。
    /// ディレクトリ・レイアウトは <see cref="EditorPaths"/>、仮想⇔実パスのマウントは
    /// <see cref="Assets.IContentMount"/> が持つ。本クラスは状態を持たない文字列操作だけ。
    /// </summary>
    public static class PathHelper
    {
        public static string Combine(string path1, string path2)
        {
            // @TODO 最適化。直接Combineする。
            return Path.Combine(path1, path2).Normalize();
        }

        /// <summary>「\」を「/」にして正規化する。</summary>
        public static string Normalize(string filePath)
        {
            return filePath.Replace("\\", "/");
        }

        /// <summary>仮想パスの末尾セグメント(表示名)を返す純関数。</summary>
        public static string GetShortName(string longName)
        {
            int indexOfLastSlash = longName.LastIndexOf('/');
            return longName.Substring(indexOfLastSlash + 1);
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
    }
}
