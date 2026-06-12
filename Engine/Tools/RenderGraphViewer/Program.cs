// RenderGraphViewer
// RenderGraph::ExportJsonが出力したJSONを自己完結なHTMLに変換し、WebView(既定ブラウザ)で開くツール。
//
// 使い方:
//   RenderGraphViewer <input.json> [-o <output.html>] [--no-open]
//
// JSONには座標情報が含まれない。グラフのレイアウトはHTML内のJavaScriptが計算する。

using System.Diagnostics;

namespace Zen.Tools.RenderGraphViewer;

internal static class Program
{
    private static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.WriteLine("Usage: RenderGraphViewer <input.json> [-o <output.html>] [--no-open]");
            return 1;
        }

        string inputPath = args[0];
        string outputPath = Path.ChangeExtension(inputPath, ".html");
        bool openAfterGenerate = true;

        for (int i = 1; i < args.Length; ++i)
        {
            switch (args[i])
            {
                case "-o" when i + 1 < args.Length:
                    outputPath = args[++i];
                    break;
                case "--no-open":
                    openAfterGenerate = false;
                    break;
            }
        }

        if (!File.Exists(inputPath))
        {
            Console.Error.WriteLine($"Failed to read: {inputPath}");
            return 1;
        }

        string json = File.ReadAllText(inputPath);

        const string token = "__RENDER_GRAPH_JSON__";
        string html = HtmlTemplate.Text.Replace(token, json);

        File.WriteAllText(outputPath, html);
        Console.WriteLine($"Generated: {Path.GetFullPath(outputPath)}");

        if (openAfterGenerate)
        {
            // 既定ブラウザ(WebView)で開く。
            Process.Start(new ProcessStartInfo
            {
                FileName = Path.GetFullPath(outputPath),
                UseShellExecute = true,
            });
        }

        return 0;
    }
}
