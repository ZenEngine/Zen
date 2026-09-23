using System;
using System.Collections.Concurrent;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;

namespace ZenEditor.Effect.Compile
{
    /// <summary>
    /// シェーダソースの版(内容のハッシュ)。Effect のカーネルは生成ソースのほかに、取り決め・骨格と、そこから推移的に
    /// import される ZnShaders 一式に依存する。推移的な import を辿る代わりに、検索パス配下の .slang 全部の内容を版に含める
    /// (保守的だが漏れない)。ファイルごとのハッシュは (更新時刻, サイズ) で覚えておき、変わったファイルだけ読み直す
    /// — 時刻だけで判定はしない(時刻が揃うと古い内容が新しいと見なされる)。
    /// </summary>
    public static class EffectSourceStamp
    {
        private static readonly ConcurrentDictionary<string, (long Ticks, long Length, string Hash)> s_files =
            new(StringComparer.OrdinalIgnoreCase);

        /// <summary>1 ファイルの内容ハッシュ(無ければ "missing")。</summary>
        public static string HashFile(string path)
        {
            var info = new FileInfo(path);
            if (!info.Exists)
            {
                return "missing";
            }
            long ticks = info.LastWriteTimeUtc.Ticks;
            long length = info.Length;
            if (s_files.TryGetValue(path, out var cached) && cached.Ticks == ticks && cached.Length == length)
            {
                return cached.Hash;
            }
            string hash = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(path)));
            s_files[path] = (ticks, length, hash);
            return hash;
        }

        /// <summary>ディレクトリ配下(再帰)の <paramref name="pattern"/> に合うファイルの、相対パス + 内容ハッシュの版。</summary>
        public static string HashDirectory(string root, string pattern = "*.slang")
        {
            if (!Directory.Exists(root))
            {
                return "missing";
            }
            var sb = new StringBuilder();
            foreach (string file in Directory.EnumerateFiles(root, pattern, SearchOption.AllDirectories)
                         .OrderBy(f => Path.GetRelativePath(root, f), StringComparer.OrdinalIgnoreCase))
            {
                sb.Append(Path.GetRelativePath(root, file).Replace('\\', '/')).Append('=').Append(HashFile(file)).Append('\n');
            }
            return Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(sb.ToString())));
        }
    }
}
