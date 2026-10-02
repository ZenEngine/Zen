using Sharpmake;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace Zen
{
    // ===== ホストツールのソース閉包マニフェスト(cook キャッシュのソーススタンプ用)=====
    //
    // binaries/tools へ出力される各ホストツール(cook/import exe・dll)について、それをリンクしている
    // **推移的依存閉包の全ソースファイル一覧**を <ツール名>.stamp.json として同じ tools ディレクトリへ書く。
    // エディタ(EngineTools.ToolSourceStamp)がこれを読み、ソース内容のハッシュを cook キャッシュキーにする。
    //
    // 狙い: バイナリ内容ハッシュ(ToolStamp)は MSVC の非決定性(TimeDateStamp/PDB GUID)で
    //  - Rebuild しただけで全再 cook(偽陽性)
    //  - マシン/ツールチェーンが違うと stamp が割れて cook キャッシュを共有できない
    // ソース閉包ハッシュはどちらも解決する。閉包は**バイナリをリンクしているのと同じ依存グラフ**から
    // 機械生成するので、手書き宣言リストの「宣言漏れ=偽陰性」が構造的に起きない(UE の手動 DDC GUID
    // bump 方式の既知の事故クラスを避ける)。
    //
    // 拾えないもの(意図した限界):
    //  - 同一表記ツールチェーンでのコード生成差(DevEnv 文字列でしか区別しない)
    //  - vendored のバイナリ .lib の中身だけの差し替え(ヘッダ/バージョンが動かない更新)
    public static class ToolStampManifest
    {
        public static void Generate(Solution solution)
        {
            // メイン sln のみ(ZenTools sln にも同じツールが入っており二重生成になるだけ)。
            if (solution is not ZenSolution)
            {
                return;
            }

            // cook 用ホストツールは構成ごとに並べて置く(Debug = tools、Profile = tools/profile。CommonProject.CookToolsTargetPath)。
            // マニフェストは各ツールの隣へ書く。
            string toolsDir = Path.Combine(Globals.OutputDirectory, "tools");
            var toolDirs = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            {
                Path.GetFullPath(toolsDir),
                Path.GetFullPath(Path.Combine(toolsDir, "profile")),
            };
            var written = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            IEnumerable<Project.Configuration> configs = solution.Configurations
                .SelectMany(c => c.IncludedProjectInfos.Select(pi => pi.Configuration));
            foreach (Project.Configuration conf in configs)
            {
                if (conf.Output != Project.Configuration.OutputType.Exe
                    && conf.Output != Project.Configuration.OutputType.Dll)
                {
                    continue;
                }
                string targetDir = Path.GetFullPath(conf.TargetPath);
                if (!toolDirs.Contains(targetDir))
                {
                    continue; // binaries/tools(とその構成別の隣)へ出るホストツールだけが対象
                }

                string toolFileName = conf.TargetFileFullNameWithExtension;
                string manifestPath = Path.Combine(targetDir, toolFileName + ".stamp.json");
                if (!written.Add(manifestPath))
                {
                    continue;
                }
                WriteManifest(manifestPath, toolFileName, conf);
            }
        }

        private static void WriteManifest(string manifestPath, string toolFileName, Project.Configuration rootConf)
        {
            // 推移的依存閉包(自分含む)を BFS で集める。
            var visited = new HashSet<Project>();
            var queue = new Queue<Project.Configuration>();
            queue.Enqueue(rootConf);
            var files = new SortedSet<string>(StringComparer.Ordinal);

            // ルートの Zen.*.sharpmake.cs(CommonProject の共通フラグ等)は全ツールの意味論に効くので
            // 常に閉包へ含める(各モジュールの .sharpmake.cs は BFS 中に追加される)。
            foreach (string sharedDefinition in Directory.EnumerateFiles(
                Globals.RootDirectory, "Zen.*.sharpmake.cs", SearchOption.TopDirectoryOnly))
            {
                AddFile(sharedDefinition, files);
            }
            while (queue.Count > 0)
            {
                Project.Configuration conf = queue.Dequeue();
                if (conf.Project == null || !visited.Add(conf.Project))
                {
                    continue;
                }
                CollectProjectFiles(conf.Project, files);
                foreach (Project.Configuration dependency in conf.ResolvedDependencies)
                {
                    queue.Enqueue(dependency);
                }
            }

            // ターゲット記述: 構成/プラットフォーム/ツールセット(DevEnv)。最適化レベルで float 結果が
            // 変わり得る(MikkTSpace 接線等)ため、構成違いは別スタンプに分ける。
            ITarget target = rootConf.Target;
            string targetText = string.Join("|",
                target.GetFragment<Platform>(),
                target.GetFragment<Optimization>(),
                target.GetFragment<DevEnv>());

            var json = new StringBuilder();
            json.Append("{\n");
            json.Append("  \"tool\": \"").Append(JsonEscape(toolFileName)).Append("\",\n");
            json.Append("  \"target\": \"").Append(JsonEscape(targetText)).Append("\",\n");
            json.Append("  \"files\": [\n");
            int index = 0;
            foreach (string file in files)
            {
                json.Append("    \"").Append(JsonEscape(file)).Append('"')
                    .Append(++index < files.Count ? ",\n" : "\n");
            }
            json.Append("  ]\n");
            json.Append("}\n");

            // 変更がある時だけ書く(mtime を無駄に進めてエディタ側の再計算を誘発しない)。
            string content = json.ToString();
            Directory.CreateDirectory(Path.GetDirectoryName(manifestPath));
            if (File.Exists(manifestPath) && File.ReadAllText(manifestPath) == content)
            {
                return;
            }
            File.WriteAllText(manifestPath, content, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        }

        // プロジェクト 1 個ぶんのソースファイル(エンジンルート相対・スラッシュ区切り)を集める。
        private static void CollectProjectFiles(Project project, SortedSet<string> files)
        {
            // 定義 .sharpmake.cs も閉包に含める(コンパイルフラグ変更 = 生成物の意味論変更になり得る)。
            AddFile(project.SharpmakeCsFileName, files);

            if (project.ResolvedSourceFiles.Count > 0)
            {
                foreach (string file in project.ResolvedSourceFiles)
                {
                    AddFile(file, files);
                }
                return;
            }

            // [Export] プロジェクト(ヘッダオンリー thirdparty)は ResolvedSourceFiles が空のことがある。
            // SourceRootPath 配下のソース/ヘッダを直接走査する。
            string root = project.SourceRootPath;
            if (string.IsNullOrEmpty(root) || !Directory.Exists(root))
            {
                return;
            }
            foreach (string file in Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories))
            {
                string extension = Path.GetExtension(file).ToLowerInvariant();
                if (extension is ".h" or ".hpp" or ".hh" or ".inl" or ".c" or ".cc" or ".cpp" or ".slang")
                {
                    AddFile(file, files);
                }
            }
        }

        private static void AddFile(string path, SortedSet<string> files)
        {
            if (string.IsNullOrEmpty(path))
            {
                return;
            }
            string relative = Util.PathGetRelative(Globals.RootDirectory, Util.SimplifyPath(path));
            files.Add(relative.Replace('\\', '/'));
        }

        private static string JsonEscape(string text)
        {
            return text.Replace("\\", "\\\\").Replace("\"", "\\\"");
        }
    }
}
