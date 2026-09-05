using Sharpmake;

namespace Zen
{
    // cooked 地形(.znasset)の形式定義 + 入出力 + 純関数ビルド(スライス/間引き/量子化)。
    // Zen-TerrainCooker(書き出し)/ ランタイム ResTerrain(読み込み)が共有する。TextureCook と同型。
    [Sharpmake.Generate]
    public class TerrainCookProject : CommonProject
    {
        public TerrainCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "TerrainCook";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);        // Guid / Span
            conf.AddPrivateDependency<AssetProject>(target);      // AssetFile(ZNAS, bulk)
            conf.AddPrivateDependency<FileSystemProject>(target); // Archive
            conf.AddPrivateDependency<ImageExrProject>(target);   // EXR 高さソースのデコード(例外隔離 lib)
            conf.AddPrivateDependency<ImageProject>(target);      // PNG16 ハイトマップ/PNG8 マスクのデコード(DecodePngGray16)
        }
    }
}
