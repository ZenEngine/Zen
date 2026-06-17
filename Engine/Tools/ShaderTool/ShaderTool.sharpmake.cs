
namespace Zen
{
    [Sharpmake.Generate]
    public class ShaderToolProject : CommonProject
    {
        public ShaderToolProject()
        {
            // シェーダビルドツール(Windows)。NullRHI の Linux ビルドでは不要。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "ShaderTool";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<SlangProject>(target);
        }
    }
}