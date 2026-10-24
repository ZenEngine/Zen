using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenToolsProject : CommonProject
    {
        public ZenToolsProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ZenTools";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Utility;
            conf.SourceFilesBuildExcludeRegex.Add(@".*");
            UseHostToolsTargetPath(conf);

            conf.AddPrivateDependency<TextureCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<TextureCookerProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<TerrainCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<TerrainCookerProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<ZenShaderCompilerProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<Fbx2AssetHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<Fbx2AssetProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<Gltf2AssetProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<MeshCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<UiLayoutCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<PrefabCookHostProject>(
                target,
                DependencySetting.OnlyBuildOrder);

            // ShaderBuild / HeaderTool は各自の .sharpmake.cs でビルド(dotnet build)を持つ独立プロジェクト。
            // ここでは build order 依存として繋ぎ、ソリューションに含める(以前は EventPreBuild で直接叩いていた)。
            conf.AddPrivateDependency<ZenShaderBuildProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<ZenHeaderToolProject>(
                target,
                DependencySetting.OnlyBuildOrder);
        }
    }
}
