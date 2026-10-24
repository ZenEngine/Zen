// ZenHeaderTool
// 制限付きヘッダパーサ。
//
// ZNCLASS() / ZNSTRUCT() / ZNENUM() / ZNPROPERTY(...) / ZNFUNCTION(...) マーカーの付いたヘッダを走査し、リフレクション登録コード
// (<Module>/Private/<Module>.generated.cpp)を生成する。
//
// 設計方針(ユーザー合意済み):
// - clang/完全なC++パースは使わない。マーカー前後の制限文法だけを読む。
//   規約から外れたコードは file(line): error で失敗させる(静かに無視しない)。
// - 出力は既存のZEN_BEGIN_REFLECT/ZEN_REFLECT_FIELDマクロ形式。
//   型の正しさは生成コードのコンパイル(offsetof/decltype)がコンパイラで検証するため、
//   このツールは「名前」さえ正しく取れればよい。
// - 属性は既知リストと照合し、タイポは生成時エラーにする。
// - 出力内容が変わらない場合はファイルを書き換えない(不要なリビルドを防ぐ)。
//
// 使い方:
//   ZenHeaderTool <SourcesRoot>
//   例: ZenHeaderTool E:\Zen\Engine\Sources

namespace Zen.Tools.ZenHeaderTool;

internal static class Program
{
    private static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.WriteLine("Usage: ZenHeaderTool <SourcesRoot>");
            return 1;
        }

        string sourcesRoot = Path.GetFullPath(args[0]);
        if (!Directory.Exists(sourcesRoot))
        {
            Console.Error.WriteLine($"error: directory not found: {sourcesRoot}");
            return 1;
        }

        bool hasErrors = false;
        int totalTypes = 0;
        int generatedFiles = 0;
        var allTypes = new List<ReflectedType>(); // 全モジュール横断の検証(RequireComponent グラフ)用

        foreach (string moduleDir in Directory.EnumerateDirectories(sourcesRoot))
        {
            string moduleName = Path.GetFileName(moduleDir);
            if (moduleName.StartsWith('.'))
            {
                continue;
            }

            var reflectedTypes = new List<ReflectedType>();

            foreach (string headerPath in EnumerateHeaders(moduleDir))
            {
                string text = File.ReadAllText(headerPath);

                // 高速事前フィルタ: マーカーが無いファイルはパースしない。
                if (!ContainsReflectionMarker(text))
                {
                    continue;
                }

                try
                {
                    var parser = new HeaderParser(headerPath, text);
                    reflectedTypes.AddRange(parser.Parse());
                }
                catch (ParseException exception)
                {
                    Console.Error.WriteLine(exception.Message);
                    hasErrors = true;
                }
            }

            if (hasErrors)
            {
                continue;
            }

            string generatedPath = Path.Combine(moduleDir, "Private", $"{moduleName}.generated.cpp");
            string schemaPath = Path.Combine(sourcesRoot, "..", "Intermediate", "Generated", "Schema",
                $"{moduleName}.schema.json");
            if (reflectedTypes.Count == 0)
            {
                // リフレクト型が無くなったモジュールの生成物は消す。
                if (File.Exists(generatedPath))
                {
                    File.Delete(generatedPath);
                    Console.WriteLine($"deleted: {generatedPath}");
                }
                if (File.Exists(schemaPath))
                {
                    File.Delete(schemaPath);
                    Console.WriteLine($"deleted: {schemaPath}");
                }
                continue;
            }

            // product レイアウト(ZNSTRUCT(Product))。計算失敗は他のパースエラーと同じ扱い。
            Dictionary<string, ProductTypeLayout> productLayouts;
            try
            {
                productLayouts = ProductLayout.ComputeAll(reflectedTypes);
            }
            catch (ParseException exception)
            {
                Console.Error.WriteLine(exception.Message);
                hasErrors = true;
                continue;
            }

            string content = CodeGenerator.Generate(moduleDir, reflectedTypes, productLayouts);
            totalTypes += reflectedTypes.Count;
            allTypes.AddRange(reflectedTypes);

            // 内容が同じなら書かない(タイムスタンプを変えずリビルドを防ぐ)。
            if (!File.Exists(generatedPath) || File.ReadAllText(generatedPath) != content)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(generatedPath)!);
                File.WriteAllText(generatedPath, content);
                ++generatedFiles;
                Console.WriteLine($"generated: {generatedPath} ({reflectedTypes.Count} types)");
            }

            // <Module>.products.generated.h(ProductTraits。Public 配下=モジュール外からも include 可)。
            string? productsHeaderPath = FindProductsHeaderPath(moduleDir, moduleName);
            if (productLayouts.Count > 0)
            {
                if (productsHeaderPath == null)
                {
                    Console.Error.WriteLine($"error: module '{moduleName}' has product structs but no Public include root.");
                    hasErrors = true;
                    continue;
                }
                string productsHeader = CodeGenerator.GenerateProductsHeader(moduleDir, reflectedTypes, productLayouts);
                if (!File.Exists(productsHeaderPath) || File.ReadAllText(productsHeaderPath) != productsHeader)
                {
                    File.WriteAllText(productsHeaderPath, productsHeader);
                    ++generatedFiles;
                    Console.WriteLine($"generated: {productsHeaderPath} ({productLayouts.Count} products)");
                }
            }
            else if (productsHeaderPath != null && File.Exists(productsHeaderPath))
            {
                File.Delete(productsHeaderPath);
                Console.WriteLine($"deleted: {productsHeaderPath}");
            }

            // schema.json(言語境界の単一真実源。エディタ側 source generator が消費する)。
            string schema = SchemaGenerator.Generate(moduleName, sourcesRoot, reflectedTypes, productLayouts);
            if (!File.Exists(schemaPath) || File.ReadAllText(schemaPath) != schema)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(schemaPath)!);
                File.WriteAllText(schemaPath, schema);
                ++generatedFiles;
                Console.WriteLine($"generated: {schemaPath}");
            }
        }

        if (hasErrors)
        {
            return 1;
        }

        // RequireComponent グラフの静的検証(全モジュール横断)。循環・未知型名は生成時エラー
        // =ランタイムは検証済み DAG を無防備に再帰できる(実行時ガード不要)。
        if (!ValidateRequireComponents(allTypes))
        {
            return 1;
        }

        // アセット正典型名(ZN_ASSET_TYPE)の衝突検証。型 ID は名前のハッシュで
        // 中央の予約表が無いため、重複・ハッシュ衝突はここで生成時に落とす。
        if (!AssetTypeDeclarations.Validate(sourcesRoot))
        {
            return 1;
        }

        Console.WriteLine($"ZenHeaderTool: {totalTypes} reflected types, {generatedFiles} files updated.");
        return 0;
    }

    /**
     * ZNCLASS(RequireComponent = X) の宣言グラフを検証する。
     * - X が既知の ZNCLASS 型でなければエラー(タイポ/手書きリフレクション型は要求先にできない)。
     * - 有効要求(基底チェーンの宣言を含む)を辺とした有向グラフに循環があればエラー(経路を名指し)。
     */
    private static bool ValidateRequireComponents(List<ReflectedType> allTypes)
    {
        var byName = allTypes.ToDictionary(t => t.Name, t => t);

        // 有効要求 = 自分〜基底チェーン(既知型の範囲)の RequireComponent を集約。
        List<string> EffectiveRequirements(ReflectedType type)
        {
            var result = new List<string>();
            for (ReflectedType? current = type;
                current != null;
                current = byName.GetValueOrDefault(current.BaseName))
            {
                result.AddRange(current.RequiredComponents);
            }
            return result;
        }

        bool ok = true;
        foreach (ReflectedType type in allTypes)
        {
            foreach (string required in type.RequiredComponents)
            {
                if (!byName.ContainsKey(required))
                {
                    Console.Error.WriteLine(
                        $"{type.HeaderPath}: error: ZNCLASS(RequireComponent = {required}) — '{required}' は既知の ZNCLASS 型ではありません(タイポ?)。");
                    ok = false;
                }
            }
        }
        if (!ok)
        {
            return false;
        }

        // DFS で循環検出(0=未訪問 1=探索中 2=完了)。探索中ノードへ戻ったら経路を報告する。
        var state = new Dictionary<string, int>();
        var path = new List<string>();

        bool Visit(ReflectedType type)
        {
            int mark = state.GetValueOrDefault(type.Name);
            if (mark == 2)
            {
                return true;
            }
            if (mark == 1)
            {
                int start = path.IndexOf(type.Name);
                string cycle = string.Join(" → ", path.Skip(start).Append(type.Name));
                Console.Error.WriteLine(
                    $"{type.HeaderPath}: error: RequireComponent が循環しています: {cycle}");
                return false;
            }
            state[type.Name] = 1;
            path.Add(type.Name);
            foreach (string required in EffectiveRequirements(type))
            {
                if (byName.TryGetValue(required, out ReflectedType? target) && !Visit(target))
                {
                    return false;
                }
            }
            path.RemoveAt(path.Count - 1);
            state[type.Name] = 2;
            return true;
        }

        foreach (ReflectedType type in allTypes)
        {
            if (!Visit(type))
            {
                return false;
            }
        }
        return true;
    }

    /** products.generated.h の置き場(Public 配下の公開 include ルート直下)。Public 無しは null。 */
    private static string? FindProductsHeaderPath(string moduleDir, string moduleName)
    {
        string publicDir = Path.Combine(moduleDir, "Public");
        if (!Directory.Exists(publicDir))
        {
            return null;
        }
        string includeRoot = Directory.EnumerateDirectories(publicDir).FirstOrDefault() ?? publicDir;
        return Path.Combine(includeRoot, $"{moduleName}.products.generated.h");
    }

    private static IEnumerable<string> EnumerateHeaders(string moduleDir)
    {
        foreach (string sub in new[] { "Public", "Private" })
        {
            string dir = Path.Combine(moduleDir, sub);
            if (!Directory.Exists(dir))
            {
                continue;
            }
            foreach (string path in Directory.EnumerateFiles(dir, "*.h", SearchOption.AllDirectories))
            {
                yield return path;
            }
        }
    }

    private static bool ContainsReflectionMarker(string text)
        => text.Contains("ZNCLASS", StringComparison.Ordinal)
        || text.Contains("ZNSTRUCT", StringComparison.Ordinal)
        || text.Contains("ZNENUM", StringComparison.Ordinal);
}
