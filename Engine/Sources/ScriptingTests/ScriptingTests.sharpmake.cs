using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ScriptingTestsProject : CommonProject
    {
        public ScriptingTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ScriptingTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<ScriptingProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
