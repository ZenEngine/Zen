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
            if (reflectedTypes.Count == 0)
            {
                // リフレクト型が無くなったモジュールの生成物は消す。
                if (File.Exists(generatedPath))
                {
                    File.Delete(generatedPath);
                    Console.WriteLine($"deleted: {generatedPath}");
                }
                continue;
            }

            string content = CodeGenerator.Generate(moduleDir, reflectedTypes);
            totalTypes += reflectedTypes.Count;

            // 内容が同じなら書かない(タイムスタンプを変えずリビルドを防ぐ)。
            if (File.Exists(generatedPath) && File.ReadAllText(generatedPath) == content)
            {
                continue;
            }

            Directory.CreateDirectory(Path.GetDirectoryName(generatedPath)!);
            File.WriteAllText(generatedPath, content);
            ++generatedFiles;
            Console.WriteLine($"generated: {generatedPath} ({reflectedTypes.Count} types)");
        }

        if (hasErrors)
        {
            return 1;
        }

        Console.WriteLine($"ZenHeaderTool: {totalTypes} reflected types, {generatedFiles} files updated.");
        return 0;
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
