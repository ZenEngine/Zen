using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenShaderCompilerProject : CommonProject
    {
        public ZenShaderCompilerProject()
        {
            // C++ Slang backend. ZenShaderBuild invokes this for single shader compile jobs.
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ShaderCompiler";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseHostToolsTargetPath(conf);

            conf.AddPrivateDependency<SlangProject>(target);
            conf.AddPrivateDependency<CxxoptsProject>(target);
        }
    }
}
