using Sharpmake;

namespace Zen
{
    // Zen-TerrainCooker: エディタの TerrainAsset(.znasset: 高さ生ファイル bulk + パラメータ)を読み、
    // セクタ分割/quadtree 間引き/R16 量子化した runtime 用 cooked .znasset(TerrainProduct)を書き出す。
    [Sharpmake.Generate]
    public class TerrainCookerProject : CommonProject
    {
        public TerrainCookerProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "TerrainCooker";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseHostToolsTargetPath(conf);
            conf.AddPrivateDependency<CxxoptsProject>(target);
            conf.AddPrivateDependency<TerrainCookProject>(target); // cooked 形式の書き出し + 純関数ビルド
            conf.AddPrivateDependency<ImageExrProject>(target);    // TerrainBuild(EXR デコード)の静的 lib
            conf.AddPrivateDependency<ImageProject>(target);       // TerrainBuild(PNG デコード)
            conf.AddPrivateDependency<AssetProject>(target);       // 入力 .znasset(payload/bulk)読み
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
