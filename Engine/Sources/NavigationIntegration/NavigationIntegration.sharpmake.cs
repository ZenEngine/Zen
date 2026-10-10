using System.IO;

namespace Zen
{
    // ナビメッシュを World へ結ぶ(Docs/Design/Navigation.md N2)。World の衝突形状(Collider・地形の物理高さ)を
    // Navigation の入力へ集め、ワールドのサブシステムとして構築・保持・デバッグ描画する。範囲(NavMeshBounds)と
    // 除外(NavModifier)のコンポーネントもここに置く。
    [Sharpmake.Generate]
    public class NavigationIntegrationProject : CommonProject
    {
        public NavigationIntegrationProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "NavigationIntegration";
        }

        public override ModuleRole Role => ModuleRole.Integration;

        protected override string ModuleApiName => "NAVIGATIONINTEGRATION";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPublicDependency<NavigationProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<RenderCoreProject>(target); // DebugDrawQueue(nav.draw)

            // ZenHeaderTool: ZNCLASS/ZNPROPERTY(NavMeshBounds / NavModifier)から NavigationIntegration.generated.cpp を再生成する
            // (Camera と同じ)。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");
        }
    }
}
