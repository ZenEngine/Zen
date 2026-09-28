using Sharpmake;

namespace Zen
{
    // 焼き込み配置(Docs/Design/ProceduralLandscape.md §5〜§6)の決定的 CPU 実装 + product 形式。
    // 決定経路(viability / 候補 / 交差判定 / 予算)は整数・固定小数のみ(float/double 禁止 = PlacementCookTests の lint が固定)。
    // 書き手 = Zen-PlacementBakeHost(ツール DLL)/ 読み手 = ランタイム ResPlacedInstances。TerrainCook と同型の lib。
    [Sharpmake.Generate]
    public class PlacementCookProject : CommonProject
    {
        public PlacementCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "PlacementCook";
        }

        // 役割(Docs/Design/Plugins.md §4)。
        public override ModuleRole Role => ModuleRole.Cook;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);         // Guid / Span
            conf.AddPublicDependency<AssetProject>(target);        // ProductBlob(product 宣言)
        }
    }
}
