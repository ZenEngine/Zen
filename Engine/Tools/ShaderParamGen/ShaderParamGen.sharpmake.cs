
namespace Zen
{
    [Sharpmake.Generate]
    public class ShaderParamGenProject : CommonProject
    {
        public ShaderParamGenProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ShaderParamGen";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.Exe;
        }
    }
}