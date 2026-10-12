using System.IO;

namespace Zen
{
    // Engine(World/Resource)と Renderer(RenderScene/features)の橋渡し層。
    // World の変更を render features へ push する RenderSceneBinder と、viewport 1 枚を描く
    // RenderViewport を持つ。結線コード(生成・注入)は EngineLoop(合成ルート)側に残す。
    [Sharpmake.Generate]
    public class RenderIntegrationProject : CommonProject
    {
        public RenderIntegrationProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderIntegration";
        }

        // 役割(Docs/Design/Plugins.md §4)。World と Renderer を結ぶ。
        public override ModuleRole Role => ModuleRole.Integration;

        // 公開シンボル(RenderSceneBinder/RenderViewport)を持つので DLL 化(Debug)。Profile/Retail は Lib(モノリシック)。
        protected override string ModuleApiName => "RENDERINTEGRATION";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // RenderSceneBinder.h が World/EntityHandle/ResourceManager(Engine)と
            // RenderScene/MeshHandle 等(Renderer)を公開ヘッダに出す → 両方 public。
            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPublicDependency<RendererProject>(target);
            conf.AddPublicDependency<WorldPartitionProject>(target); // 静的ジオメトリの受け手(IStaticGeometrySink)
            conf.AddPrivateDependency<CoreProject>(target);
            // ブリッジが RenderMeshData(cooked CPU payload)を RenderMeshSystem へ渡して GPU 化する(.cpp のみ)。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // 川の流れの焼き(River.md §12)が岩などのコライダーを障害物に読む(ボディ無しの空間クエリ層。.cpp のみ)。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);

            // シェーダーコンパイラ生成の .g.h(PerView ミラー)を使用する。
            AddGeneratedShaderHeaders(conf, target);

            // 注意: この モジュールの TU に静的自己登録(ZNCLASS/CVar/ConsoleCommand)を足す場合は
            // Entry.sharpmake.cs の非 Debug whole-archive リストへの追加が必要になる。
            // ZenHeaderTool: ZNSTRUCT/ZNPROPERTY 等のマーカーから <Module>.generated.cpp を再生成する(Engine と同じ)。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");

        }
    }
}
