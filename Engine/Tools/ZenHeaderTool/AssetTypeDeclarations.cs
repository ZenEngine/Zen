// アセット正典型名の検証(C++ 側)。
//
// wire アセット型 ID は「正典型名の FNV-1a 32bit」で、数値を人間が選ぶ場所は存在しない
// (`ZN_ASSET_TYPE`)。中央の予約表を持たない代わりに、**宣言を全部集めて衝突を生成時エラーにする**
// のがこの検証の役目。
//
// 落とすもの:
//   - 同じ正典型名が 2 回宣言された = 別の型が同じ wire 型 ID を持つ
//   - 別々の名前が同じ 32bit ハッシュに落ちた = 実アセットで型を取り違える
//   - AssetTypeNames:: の名前がタイポで解決できない

using System.Text.RegularExpressions;

namespace Zen.Tools.ZenHeaderTool;

internal sealed record AssetTypeDeclaration(string Name, string Path, int Line);

internal static class AssetTypeDeclarations
{
    // AssetTypeNames.h の共有名: inline constexpr const char8_t* kStaticMesh{ u8"Zen.StaticMesh" };
    private static readonly Regex SharedName =
        new(@"const\s+char8_t\*\s+(?<key>\w+)\s*\{\s*u8""(?<name>[^""]+)""\s*\}", RegexOptions.Compiled);

    // ZN_ASSET_TYPE(u8"Zen.Prefab") / ZN_ASSET_TYPE(AssetTypeNames::kStaticMesh)
    private static readonly Regex Declaration =
        new(@"ZN_ASSET_TYPE\(\s*(?:u8""(?<literal>[^""]+)""|AssetTypeNames::(?<key>\w+))\s*\)", RegexOptions.Compiled);

    public static uint Hash(string canonicalName)
    {
        uint hash = 2166136261u;
        foreach (char c in canonicalName)
        {
            hash = (hash ^ c) * 16777619u;
        }
        return hash;
    }

    public static bool Validate(string sourcesRoot)
    {
        Dictionary<string, string> sharedNames = CollectSharedNames(sourcesRoot);
        var declarations = new List<AssetTypeDeclaration>();
        bool ok = true;

        foreach (string path in EnumerateHeaders(sourcesRoot))
        {
            string text = File.ReadAllText(path);
            if (!text.Contains("ZN_ASSET_TYPE(", StringComparison.Ordinal))
            {
                continue;
            }

            foreach (Match match in Declaration.Matches(text))
            {
                string name;
                if (match.Groups["literal"].Success)
                {
                    name = match.Groups["literal"].Value;
                }
                else
                {
                    string key = match.Groups["key"].Value;
                    if (!sharedNames.TryGetValue(key, out string? resolved))
                    {
                        Console.Error.WriteLine(
                            $"{path}({LineOf(text, match.Index)}): error: ZN_ASSET_TYPE(AssetTypeNames::{key}) — "
                            + "その名前は AssetTypeNames.h にありません(タイポ?)。");
                        ok = false;
                        continue;
                    }
                    name = resolved;
                }
                declarations.Add(new AssetTypeDeclaration(name, path, LineOf(text, match.Index)));
            }
        }

        // 1) 同じ名前が 2 回 = 別々の型が同じ wire 型 ID になる。
        foreach (IGrouping<string, AssetTypeDeclaration> group in
            declarations.GroupBy(d => d.Name, StringComparer.Ordinal).Where(g => g.Count() > 1))
        {
            Console.Error.WriteLine(
                $"error: 正典型名 '{group.Key}' が {group.Count()} 回宣言されています"
                + "(別々の型が同じ wire 型 ID になります):");
            foreach (AssetTypeDeclaration d in group)
            {
                Console.Error.WriteLine($"    {d.Path}({d.Line})");
            }
            ok = false;
        }

        // 2) 別々の名前が同じ 32bit ハッシュ = 実アセットで型を取り違える。
        foreach (IGrouping<uint, string> group in declarations
            .Select(d => d.Name).Distinct(StringComparer.Ordinal).GroupBy(Hash).Where(g => g.Count() > 1))
        {
            Console.Error.WriteLine(
                $"error: 正典型名のハッシュ衝突(0x{group.Key:X8}): {string.Join(" / ", group)}"
                + " — どちらかの名前を変えてください(既存アセットは resave が要ります)。");
            ok = false;
        }

        return ok;
    }

    private static Dictionary<string, string> CollectSharedNames(string sourcesRoot)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (string path in Directory.EnumerateFiles(sourcesRoot, "AssetTypeNames.h", SearchOption.AllDirectories))
        {
            foreach (Match match in SharedName.Matches(File.ReadAllText(path)))
            {
                result[match.Groups["key"].Value] = match.Groups["name"].Value;
            }
        }
        return result;
    }

    private static IEnumerable<string> EnumerateHeaders(string sourcesRoot)
    {
        foreach (string path in Directory.EnumerateFiles(sourcesRoot, "*.h", SearchOption.AllDirectories))
        {
            string normalized = path.Replace(Path.DirectorySeparatorChar, '/');
            if (normalized.Contains("/obj/", StringComparison.Ordinal)
                || normalized.Contains("/bin/", StringComparison.Ordinal)
                || normalized.Contains("/.vs/", StringComparison.Ordinal))
            {
                continue;
            }
            yield return path;
        }
    }

    private static int LineOf(string text, int index) =>
        text.AsSpan(0, index).Count('\n') + 1;
}
