using System.IO;
using Sharpmake;

namespace Zen
{
    // Prefab の cook(中間 JSON → タグ付きバイナリ)を C ABI で公開する cooker DLL。
    // エディタ(C#)が PrefabCooker.cs から P/Invoke する。
    //
    // cooked の意味論(fieldId・kind・継承順)の真実は C++ の TypeInfo ただ 1 つなので、変換は必ずこの DLL を通す。
    // Engine に依存するのは **コンポーネント型の reflection 登録**が要るため(TransformComponent 等を
    // 型名から生成してフィールドを流し込む)。描画には触らない = ヘッドレスで動く。
    [Sharpmake.Generate]
    public class PrefabCookHostProject : CommonProject
    {
        public PrefabCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "PrefabCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-PrefabCookHost.dll
            UseHostToolsTargetPath(conf);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // コンポーネント型(TransformComponent / StaticMeshComponent / Light…)の reflection 登録は Engine。
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<JsonProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // モジュールは Debug で DLL なので、エディタが P/Invoke でこの DLL をロードするとき依存も
            // 同じディレクトリに要る(C# 側は SetDllDirectory(binaries/tools) しか張らない)。
            // ビルドの度にリンク相手そのものを上書きコピーする ── 古い snapshot が残ると、リンク時と
            // ロード時で別バージョンの Zen-Core を掴む(= 静かな ABI ずれ)ため。
            string moduleBinaries = Path.Combine(
                Globals.OutputDirectory,
                target.Platform.ToString(),
                target.Optimization.ToString().ToLowerInvariant());
            // Zen-Engine.dll の推移的な依存まで含める(Engine → AppCore / RenderCore → Rhi)。
            // Rhi はロードされるだけでデバイスは作らない(cook はヘッドレス)。WinPixEventRuntime.dll は
            // 既に tools にある。Mesh/MeshCook はモジュール DLL ではない(静的リンク)ので列挙しない。
            string[] modules =
            {
                "Zen-Core.dll", "Zen-FileSystem.dll", "Zen-Json.dll", "Zen-Io.dll",
                "Zen-Asset.dll", "Zen-AppCore.dll", "Zen-Rhi.dll", "Zen-RenderCore.dll", "Zen-Engine.dll",
            };
            foreach (string module in modules)
            {
                conf.EventPostBuild.Add(
                    $@"copy /Y ""{Path.Combine(moduleBinaries, module)}"" ""{HostToolsTargetPath}""");
            }
        }
    }
}
