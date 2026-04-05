using Sharpmake;

[module: Sharpmake.DebugProjectName("Sharpmake.Zen")]

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenSolution : Sharpmake.Solution
    {
        public ZenSolution()
            : base(typeof(CommonTarget))
        {
            IsFileNameToLower = false;

            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Zen";
        }

        [ConfigurePriority(ConfigurePriorities.All)]
        [Configure()]
        public virtual void ConfigureAll(Configuration conf, CommonTarget target)
        {
            conf.SolutionFileName = "[solution.Name]_[target.Platform]";
            conf.SolutionPath = @"[solution.SharpmakeCsPath]\projects";

            conf.AddProject<ShaderParamGenProject>(target);
        }
    }
}