using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class RendererProject : CommonProject
    {
        public RendererProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Renderer";
        }

        // Debug=DLL / 非Debug=モノリシックLib(base が決める)。静的 Lib を複数モジュールへリンクすると
        // 静的変数(CVar/TypeRegistry 登録)がモジュールごとに重複するため、Debug は DLL であること。
        protected override string ModuleApiName => "RENDERER";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            EnableSharedRhiPch(conf);

            conf.AddPublicDependency<RenderCoreProject>(target);
            // ShaderLibrary が DXIL を実行時ロードする(生成物の読み込み)。
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            // MeshFeature が znasset(RenderMeshData)を読み StaticMesh を生成する。
            conf.AddPrivateDependency<MeshCookProject>(target);
            conf.AddPrivateDependency<TerrainCookProject>(target); // 編集セッションが cook と同じ純関数/定数(WorldDataBuild.h)を使う
            conf.AddPublicDependency<PlacementCookProject>(target); // 配置 product / viability 命令列(PlacementFeature)
            // EditorIconFeature がアイコン PNG(Engine/Assets/Icons/Editor)を起動時デコードする。
            conf.AddPrivateDependency<ImageProject>(target);
            // TextureStreamer がタイルヒープの割り当てに OffsetAllocator を直接使う(RenderCore の public 依存は
            // DLL 境界で切れるので、使う本モジュールが直接宣言する。RenderCore と同じ流儀)。
            conf.AddPrivateDependency<OffsetAllocatorProject>(target);
            // GPU メモリのダンプ(Diagnostics/GpuMemoryDump)が JSON を書く。
            conf.AddPrivateDependency<JsonProject>(target);

            // シェーダーコンパイラ生成の .g.h(パス定数ミラー)を使用する。
            AddGeneratedShaderHeaders(conf, target);

            // ZenHeaderTool: ZNSTRUCT/ZNPROPERTY 等のマーカーから <Module>.generated.cpp を再生成する(Engine と同じ)。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");
        }
    }
}