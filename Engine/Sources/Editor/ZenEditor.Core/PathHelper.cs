using System.IO;
using System.Text;

namespace ZenEditor.Core
{
    public static class PathHelper
    {
        public static void Append(StringBuilder sb, string suffix)
        {
            if (sb.Length > 0)
            {
                if (sb[sb.Length - 1] != '/')
                {
                    sb.Append('/');
                }
            }
            sb.Append(suffix);
        }

        public static string Combine(string path1, string path2)
        {
            // @TODO 最適化。直接Combineする。
            return Path.Combine(path1, path2).Normalize();
        }

        /// <summary>
        /// 「\\」を「/」にして正規化します。
        /// </summary>
        /// <param name="filePath">ファイルパス</param>
        /// <returns>正規化されたファイルパス</returns>
        public static string Normalize(string filePath)
        {
            return filePath.Replace("\\", "/");
        }
    }
}
