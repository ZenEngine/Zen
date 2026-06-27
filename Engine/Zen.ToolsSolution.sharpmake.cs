using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenToolsSolution : Sharpmake.Solution
    {
        public ZenToolsSolution()
            : base(typeof(CommonTarget))
        {
            IsFileNameToLower = false;

            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ZenTools";
        }

        [ConfigurePriority(ConfigurePriorities.All)]
        [Configure]
        public virtual void ConfigureAll(Configuration conf, CommonTarget target)
        {
            conf.SolutionFileName = $"[solution.Name]_[target.Platform]";
            conf.SolutionPath = @"[solution.SharpmakeCsPath]";

            conf.AddProject<ZenToolsProject>(target);
        }
    }
}
