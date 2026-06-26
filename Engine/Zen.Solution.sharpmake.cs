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
            conf.SolutionFileName = $"[solution.Name]_[target.Platform]_{target.GraphicAPI}";
            conf.SolutionPath = @"[solution.SharpmakeCsPath]";

            conf.AddProject<EntryProject>(target);
            conf.AddProject<ProjectProject>(target);
            conf.AddProject<InputProject>(target);
            // Shader tools are Windows-only for now.
            if (target.Platform == Platform.win64)
            {
                conf.AddProject<TextureCookerProject>(target);
                conf.AddProject<ZenShaderCompilerProject>(target);
                conf.AddProject<ZenShaderBuildProject>(target);
                conf.AddProject<ShaderAssetsProject>(target);
                conf.AddProject<ZenShaderBuildTestsProject>(target);
            }
            conf.AddProject<AssetTestsProject>(target);
            conf.AddProject<CoreTestsProject>(target);
            conf.AddProject<EngineTestsProject>(target);
            conf.AddProject<ImageTestsProject>(target);
            conf.AddProject<InputTestsProject>(target);
            conf.AddProject<IoTestsProject>(target);
            conf.AddProject<JsonTestsProject>(target);
            conf.AddProject<NetTestsProject>(target);
            conf.AddProject<RenderCoreTestsProject>(target);
            conf.AddProject<RhiTestsProject>(target);
        }
    }
}
