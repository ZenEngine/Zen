using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;

namespace ZenEditor.StressGen
{
    /// <summary>
    /// コンテンツブラウザ負荷試験用のデータセット生成器(独立ツール)。
    /// 大量の <c>.znasset</c>(ヘッダのみ・payload 空)を生成する。ブラウザは走査時にヘッダの
    /// <see cref="AssetId"/>/AssetTypeId だけ読むので、payload は不要で1ファイル数十バイトに収まる。
    ///
    /// 形(分布)を制御できるのが肝: 全体数だけでなく「1フォルダに集中する病的フォルダ(--hot)」を
    /// 仕込めるようにして、グリッド仮想化/フィルタの最悪ケースを再現する。
    /// </summary>
    internal static class Program
    {
        private static int Main(string[] args)
        {
            var rest = new List<string>(args);
            if (rest.Count == 0 || rest[0] is "-h" or "--help" or "help")
            {
                PrintUsage();
                return rest.Count == 0 ? 1 : 0;
            }

            string? outDir = TakeOption(rest, "--out");
            if (string.IsNullOrEmpty(outDir))
            {
                Console.Error.WriteLine("error: missing --out <dir>.");
                PrintUsage();
                return 1;
            }

            int total = TakeInt(rest, "--total", 100_000);
            int maxPerFolder = Math.Max(1, TakeInt(rest, "--max-per-folder", 500));
            int depth = Math.Max(1, TakeInt(rest, "--depth", 4));
            int hot = Math.Clamp(TakeInt(rest, "--hot", 30_000), 0, total);
            int seed = TakeInt(rest, "--seed", 12345);
            if (total <= 0)
            {
                Console.Error.WriteLine("error: --total must be > 0.");
                return 1;
            }

            outDir = Path.GetFullPath(outDir);
            string contentRoot = Path.Combine(outDir, "Assets");
            string hotDir = Path.Combine(contentRoot, "Hot");

            // 通常フォルダ(病的フォルダ除く)を depth 段のツリーに配る。葉フォルダだけがファイルを持ち、
            // 中間フォルダは「サブフォルダのみ」を持つ(実プロジェクトに近い形)。
            int restFiles = total - hot;
            int leafCount = restFiles > 0 ? Math.Max(1, (restFiles + maxPerFolder - 1) / maxPerFolder) : 0;
            int branch = leafCount > 0 ? Math.Max(2, (int)Math.Ceiling(Math.Pow(leafCount, 1.0 / depth))) : 0;
            string[] leaves = leafCount > 0 ? BuildLeafFolders(contentRoot, leafCount, depth, branch) : Array.Empty<string>();

            // ディレクトリを先に作る(中間の親も暗黙生成)。
            Directory.CreateDirectory(contentRoot);
            if (hot > 0)
            {
                Directory.CreateDirectory(hotDir);
            }
            foreach (string leaf in leaves)
            {
                Directory.CreateDirectory(leaf);
            }

            // エディタから直接開けるよう .znproj を置く(Assets/ がコンテンツルートに固定マップされる)。
            string projPath = Path.Combine(outDir, "Stress.znproj");
            File.WriteAllText(projPath, "FileVersion = 1\nEngineVersion = \"0.1.0\"\n");

            // 合成の型 ID(必要なら IAssetTypeRegistry の wire id に合わせると型名が出る)。
            uint[] typeIds = { 1, 2, 3, 4 };

            Console.WriteLine($"Generating {total:N0} assets into {contentRoot} ...");
            var sw = Stopwatch.StartNew();
            int done = 0;

            Parallel.For(
                0, total,
                () => new Random(seed + Environment.CurrentManagedThreadId),
                (i, _, rng) =>
                {
                    string dir = i < hot ? hotDir : leaves[(i - hot) % leaves.Length];
                    string path = Path.Combine(dir, "Asset_" + i.ToString() + AssetFile.Extension);
                    var header = new AssetFileHeader
                    {
                        AssetId = AssetId.New(),
                        AssetTypeId = typeIds[rng.Next(typeIds.Length)],
                        SchemaVersion = 1,
                    };
                    AssetFile.Save(path, header, ReadOnlySpan<byte>.Empty);

                    int n = Interlocked.Increment(ref done);
                    if (n % 20_000 == 0)
                    {
                        Console.WriteLine($"  {n:N0} / {total:N0}");
                    }
                    return rng;
                },
                _ => { });

            sw.Stop();
            double sec = sw.Elapsed.TotalSeconds;
            Console.WriteLine($"Done: {total:N0} assets in {sec:F1}s ({total / Math.Max(sec, 0.001):N0}/s)");
            Console.WriteLine($"  hot folder : {hotDir} ({hot:N0} files)");
            Console.WriteLine($"  normal     : {leaves.Length:N0} leaf folders (depth {depth}, branch {branch}, <= {maxPerFolder}/folder)");
            Console.WriteLine($"  content    : {contentRoot}");
            Console.WriteLine($"Open in editor with project: {projPath}");
            return 0;
        }

        // i を branch 進数 depth 桁に分解して葉パスにする。桁が共有プレフィックスになり実ツリーを成す。
        private static string[] BuildLeafFolders(string root, int leafCount, int depth, int branch)
        {
            var leaves = new string[leafCount];
            for (int i = 0; i < leafCount; i++)
            {
                var sb = new StringBuilder(root);
                int n = i;
                for (int d = 0; d < depth; d++)
                {
                    int seg = n % branch;
                    n /= branch;
                    sb.Append(Path.DirectorySeparatorChar).Append('d').Append(d).Append('_').Append(seg);
                }
                leaves[i] = sb.ToString();
            }
            return leaves;
        }

        // "--name value" を取り出して除去(無ければ null)。
        private static string? TakeOption(List<string> args, string name)
        {
            int i = args.IndexOf(name);
            if (i < 0 || i + 1 >= args.Count)
            {
                return null;
            }
            string value = args[i + 1];
            args.RemoveRange(i, 2);
            return value;
        }

        private static int TakeInt(List<string> args, string name, int defaultValue)
        {
            string? v = TakeOption(args, name);
            return v != null && int.TryParse(v, out int n) ? n : defaultValue;
        }

        private static void PrintUsage()
        {
            Console.WriteLine(
                """
                zen-stressgen - content browser stress dataset generator.
                Generates many tiny .znasset files (header only) + a Stress.znproj to open.

                Usage:
                  zen-stressgen --out <dir> [options]

                Options:
                  --out <dir>            Output root. Assets go under <dir>/Assets, project at <dir>/Stress.znproj  (required)
                  --total <N>            Total asset count                     (default: 100000)
                  --hot <N>              Files crammed into one folder (/Hot) — the pathological case (default: 30000)
                  --max-per-folder <N>   Max files per normal leaf folder      (default: 500)
                  --depth <N>            Folder tree depth for normal folders  (default: 4)
                  --seed <N>             RNG seed (shape is reproducible)      (default: 12345)

                Example:
                  zen-stressgen --out E:/Zen/Stress --total 100000 --hot 30000
                """);
        }
    }
}
