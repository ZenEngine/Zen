using System;
using System.IO;
using System.Linq;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット名の正規化ルール。OS のファイル名禁止文字(<c>/ ? : * " &lt; &gt; | \</c> 等)に加え、
    /// <c>^</c> と空白も許可しない(パス/コマンドライン/URL 等での取り回しを安全にするため)。
    /// アセットの新規作成・複製・改名・インポート採用は、最終的にこのルールでファイル名を確定する
    /// (<see cref="ContentDatabase"/> の書込み/改名境界で適用)。フォルダ名は対象外(空白等を許可)。
    /// </summary>
    public static class AssetNaming
    {
        // OS 禁止文字 + '^' + 空白(/ ? は多くの環境で OS 禁止に含まれるが、保険として明示)。
        private static readonly char[] Forbidden =
            Path.GetInvalidFileNameChars().Concat(new[] { '^', ' ', '/', '?' }).Distinct().ToArray();

        /// <summary>禁止文字の一覧(名前入力欄のタイプ/ペーストを入力時点で弾くフィルタ用)。</summary>
        public static string ForbiddenCharacters { get; } = new string(Forbidden);

        /// <summary>禁止文字を含まず、空でもないか。</summary>
        public static bool IsValid(string name) =>
            !string.IsNullOrWhiteSpace(name) && name.IndexOfAny(Forbidden) < 0;

        /// <summary>禁止文字を取り除いた名前(除去方式)。空になったら <paramref name="fallback"/>。</summary>
        public static string Sanitize(string? name, string fallback = "Asset")
        {
            if (string.IsNullOrEmpty(name))
            {
                return fallback;
            }
            var sb = new StringBuilder(name.Length);
            foreach (char c in name)
            {
                if (Array.IndexOf(Forbidden, c) < 0)
                {
                    sb.Append(c);
                }
            }
            return sb.Length == 0 ? fallback : sb.ToString();
        }

        /// <summary>拡張子付きファイル名の stem だけをサニタイズして返す(拡張子は保持)。</summary>
        public static string SanitizeFileName(string fileName, string fallback = "Asset") =>
            Sanitize(Path.GetFileNameWithoutExtension(fileName), fallback) + Path.GetExtension(fileName);
    }
}
