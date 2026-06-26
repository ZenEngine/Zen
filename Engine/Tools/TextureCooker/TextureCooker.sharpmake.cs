using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class TextureCookerProject : CommonProject
    {
        public TextureCookerProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "TextureCooker";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseHostToolsTargetPath(conf);
        }
    }
}
