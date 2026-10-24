using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ランタイム product レイアウトの版スタンプ。真実は ZenHeaderTool が出力する
    /// <c>Engine/Intermediate/Generated/Schema/*.schema.json</c>(各 product の Version=レイアウトハッシュを
    /// 含む生成入力)で、その内容の合成ハッシュを 1 個に畳んだもの。
    ///
    /// cook-on-resolve の staleness 判定(AssetPathResolver の staticKey)へ<b>基盤側で一律に</b>混ぜる —
    /// product フォーマット変更(シリアライズ移行等)で旧 cooked が自動的に stale になり再 cook される
    /// (「ランタイムだけ新しくなり、キャッシュ済み cooked が version 不一致でロードできない」クラスの
    /// 事故を構造的に消す)。各 cooker の CacheStamp へ手動で足す方式は追加漏れが起きるため採らない。
    ///
    /// スタンプはプロセス寿命でキャッシュする: schema.json の変更 = 生成 C# writer(ProductVersion 定数)も
    /// 変わる = エディタの再ビルド/再起動が前提なので、実行中の再読みは不要。
    /// </summary>
    public static class ProductSchemaStamp
    {
        private static readonly object Gate = new();
        private static string? _current;

        /// <summary>現在のスタンプ。schema ディレクトリ未発見は "none"(従来キー相当=退行しない)。</summary>
        public static string Current
        {
            get
            {
                lock (Gate)
                {
                    return _current ??= ComputeFor(FindDefaultSchemaDirectory());
                }
            }
        }

        /// <summary>テスト専用: キャッシュを破棄して次回 <see cref="Current"/> を再計算させる。</summary>
        internal static void ResetForTests()
        {
            lock (Gate)
            {
                _current = null;
            }
        }

        /// <summary>
        /// 指定ディレクトリの *.schema.json からスタンプを計算する(純関数・テスト可能)。
        /// ファイル名順に「名前:内容ハッシュ」を連結して再ハッシュ = ファイルの増減・改名・内容変更の
        /// 全てで値が変わる。ディレクトリ無し/空は "none"。
        /// </summary>
        public static string ComputeFor(string? schemaDirectory)
        {
            if (string.IsNullOrEmpty(schemaDirectory) || !Directory.Exists(schemaDirectory))
            {
                return "none";
            }
            var builder = new StringBuilder();
            foreach (string file in Directory.GetFiles(schemaDirectory, "*.schema.json")
                         .OrderBy(Path.GetFileName, StringComparer.OrdinalIgnoreCase))
            {
                builder.Append(Path.GetFileName(file)).Append(':')
                    .Append(CookManifest.HashFileHex(file)).Append(';');
            }
            return builder.Length == 0 ? "none" : AssetHash.OfStringHex(builder.ToString());
        }

        // dev レイアウトの探索: EditorPaths.EngineDir 起点(テスト/明示構成)を最優先し、次に
        // エディタ exe から上方向へ辿って Intermediate/Generated/Schema を探す
        // (RuntimeLocator の binaries/win64 探索と同型。バイナリ配布等で見つからなければ "none")。
        private static string? FindDefaultSchemaDirectory()
        {
            foreach (string root in EnumerateSearchRoots())
            {
                string candidate = Path.Combine(root, "Intermediate", "Generated", "Schema");
                if (Directory.Exists(candidate))
                {
                    return candidate;
                }
            }
            return null;
        }

        private static IEnumerable<string> EnumerateSearchRoots()
        {
            if (!string.IsNullOrEmpty(EditorPaths.EngineDir))
            {
                yield return EditorPaths.EngineDir;
            }
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                yield return dir.FullName;
            }
        }
    }
}
