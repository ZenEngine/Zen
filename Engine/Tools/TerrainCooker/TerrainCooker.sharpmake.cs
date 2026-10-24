using Sharpmake;

namespace Zen
{
    // Zen-TerrainCooker: エディタの TerrainAsset(.znasset: 高さ生ファイル bulk + パラメータ)を読み、
    // セクタ分割/quadtree 間引き/R16 量子化した runtime 用 cooked .znasset(TerrainProduct)を書き出す。
    // 本体は Zen-TerrainCookHost.dll(ZenCookTerrain)。この exe は CLI の薄いラッパ(TextureCooker と同型)。
    [Sharpmake.Generate]
    public class TerrainCookerProject : CommonProject
    {
        public TerrainCookerProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "TerrainCooker";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseCookToolsTargetPath(conf, target);
            conf.AddPrivateDependency<CxxoptsProject>(target);
            conf.AddPrivateDependency<TerrainCookHostProject>(target); // cook 本体(Public/TerrainCookHost.h + import lib)
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
