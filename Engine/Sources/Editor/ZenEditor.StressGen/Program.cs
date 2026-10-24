using System;
using System.Buffers.Binary;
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
            int hot = Math.Clamp(TakeInt(rest, "--hot", 30_000), 0, Math.Max(0, total));
            int seed = TakeInt(rest, "--seed", 12345);
            // サムネイル負荷試験用: HotThumbnail フォルダへ「サムネ付き」アセットを N 件詰める。
            // --total 0 と併用すると、既存データセットに触れずこのフォルダだけを追加できる。
            int thumbHot = Math.Max(0, TakeInt(rest, "--thumb-hot", 0));
            int thumbSize = Math.Clamp(TakeInt(rest, "--thumb-size", 96), 8, 512);
            if (total < 0)
            {
                Console.Error.WriteLine("error: --total must be >= 0.");
                return 1;
            }
            if (total == 0 && thumbHot == 0)
            {
                Console.Error.WriteLine("error: nothing to generate (--total and --thumb-hot are both 0).");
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
            // 負荷生成用のダミー型 ID(実在の型と一致させる必要はない)。
            AssetTypeId[] typeIds = { new(1), new(2), new(3), new(4) };

            if (total > 0)
            {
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
            }

            // サムネ付きアセットを1フォルダ(HotThumbnail)へ詰める。サムネのデコード/メモリ/遅延読みを負荷試験する。
            if (thumbHot > 0)
            {
                string thumbDir = Path.Combine(contentRoot, "HotThumbnail");
                Directory.CreateDirectory(thumbDir);
                Console.WriteLine($"Generating {thumbHot:N0} thumbnailed assets ({thumbSize}x{thumbSize}) into {thumbDir} ...");
                var tsw = Stopwatch.StartNew();
                int tdone = 0;

                Parallel.For(0, thumbHot, i =>
                {
                    string path = Path.Combine(thumbDir, "Thumb_" + i.ToString() + AssetFile.Extension);
                    var header = new AssetFileHeader
                    {
                        AssetId = AssetId.New(),
                        AssetTypeId = typeIds[i % typeIds.Length],
                        SchemaVersion = 1,
                        Thumbnail = MakeThumbnail(i, thumbSize),
                    };
                    AssetFile.Save(path, header, ReadOnlySpan<byte>.Empty);

                    int n = Interlocked.Increment(ref tdone);
                    if (n % 2_000 == 0)
                    {
                        Console.WriteLine($"  {n:N0} / {thumbHot:N0}");
                    }
                });

                tsw.Stop();
                double tsec = tsw.Elapsed.TotalSeconds;
                Console.WriteLine($"Done: {thumbHot:N0} thumbnailed assets in {tsec:F1}s ({thumbHot / Math.Max(tsec, 0.001):N0}/s)");
                Console.WriteLine($"  thumb folder: {thumbDir} ({thumbSize}x{thumbSize} RGBA, ~{(8 + thumbSize * thumbSize * 4) / 1024}KB each)");
            }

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

        // 合成サムネイル blob を作る。自己記述形式 [w:i32][h:i32][rgba8...] は ZenEditor.Image.Thumbnail と同形(reflection ゼロ)。
        // index ごとに色相を変え(黄金角で散らす)、位置グラデーションを掛けてタイルが見分けられるようにする。
        private static byte[] MakeThumbnail(int index, int size)
        {
            byte[] blob = new byte[8 + size * size * 4];
            BinaryPrimitives.WriteInt32LittleEndian(blob.AsSpan(0), size);
            BinaryPrimitives.WriteInt32LittleEndian(blob.AsSpan(4), size);

            (byte br, byte bg, byte bb) = Hue(index * 0.61803398875); // 黄金角 ≒ 隣接 index でも色が大きく変わる
            int max = Math.Max(1, size - 1);
            int o = 8;
            for (int y = 0; y < size; y++)
            {
                byte fy = (byte)(y * 255 / max);
                for (int x = 0; x < size; x++)
                {
                    byte fx = (byte)(x * 255 / max);
                    blob[o++] = (byte)((br + fx) / 2);
                    blob[o++] = (byte)((bg + fy) / 2);
                    blob[o++] = (byte)((bb + (fx ^ fy)) / 2);
                    blob[o++] = 255;
                }
            }
            return blob;
        }

        // 色相環(t を 1 周とみなす)→ RGB。簡易 HSV(S=V=1)。
        private static (byte R, byte G, byte B) Hue(double t)
        {
            double h = (t - Math.Floor(t)) * 6.0;
            double x = 1 - Math.Abs(h % 2 - 1);
            double r, g, b;
            switch ((int)h)
            {
                case 0: r = 1; g = x; b = 0; break;
                case 1: r = x; g = 1; b = 0; break;
                case 2: r = 0; g = 1; b = x; break;
                case 3: r = 0; g = x; b = 1; break;
                case 4: r = x; g = 0; b = 1; break;
                default: r = 1; g = 0; b = x; break;
            }
            return ((byte)(r * 255), (byte)(g * 255), (byte)(b * 255));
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
                  --total <N>            Total asset count (header only)        (default: 100000; 0 = skip)
                  --hot <N>              Files crammed into one folder (/Hot) — the pathological case (default: 30000)
                  --max-per-folder <N>   Max files per normal leaf folder      (default: 500)
                  --depth <N>            Folder tree depth for normal folders  (default: 4)
                  --seed <N>             RNG seed (shape is reproducible)      (default: 12345)
                  --thumb-hot <N>        Thumbnailed assets crammed into /HotThumbnail (thumbnail stress) (default: 0)
                  --thumb-size <N>       Thumbnail edge length in pixels       (default: 96, clamped 8..512)

                Examples:
                  zen-stressgen --out E:/Zen/Stress --total 100000 --hot 30000
                  zen-stressgen --out E:/ZenBig --total 0 --thumb-hot 10000   # add only the thumbnail folder
                """);
        }
    }
}
