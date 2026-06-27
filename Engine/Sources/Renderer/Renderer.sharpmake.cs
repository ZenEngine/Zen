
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

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RenderCoreProject>(target);
            // ShaderLibrary が DXIL を実行時ロードする(生成物の読み込み)。
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            // MeshFeature が znasset(RenderMeshData)を読み StaticMesh を生成する。
            conf.AddPrivateDependency<MeshCookProject>(target);
        }
    }
}