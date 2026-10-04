using Sharpmake;

namespace Zen
{
    // 焼き込み配置(Docs/Design/ProceduralLandscape.md §6)の焼きを C ABI で公開する DLL(binaries/tools/Zen-PlacementBakeHost.dll)。
    // エディタ/CLI(C# ZenEditor.Placement)が P/Invoke する: レシピ('PLRC')+ cooked 地形(WorldData)+ 台帳('PLOV')+ 前回 product
    // → PlacementCook の決定実装で焼き、'PLCD' product(.znasset)と占有マスクを書く。
    [Sharpmake.Generate]
    public class PlacementBakeHostProject : CommonProject
    {
        public PlacementBakeHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "PlacementBakeHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll;
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            conf.AddPrivateDependency<PlacementCookProject>(target); // 決定実装 + product 書き出し
            conf.AddPrivateDependency<TerrainCookProject>(target);   // cooked 地形 product の読み(WorldData ノード)
            conf.AddPrivateDependency<AssetProject>(target);         // .znasset(payload/bulk)
            conf.AddPrivateDependency<CoreProject>(target);

            // 焼きは重い(セクタ × 候補)。Debug でも本 DLL 自身のコードは速度最適化する(CRT/IDL は変えない)。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
        }
    }
}
