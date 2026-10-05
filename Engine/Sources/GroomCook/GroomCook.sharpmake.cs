using Sharpmake;

namespace Zen
{
    // ストランドの髪(Docs/Design/StrandHair.md §2)の cook: 曲線の再サンプル(頂点 LOD)・クラスタ・並べ替え(本数 LOD)・
    // ガイド・量子化の決定的 CPU 実装。書き手 = エディタ / CLI の cook、読み手 = ランタイム(HairFeature)。PlacementCook と同型の lib。
    [Sharpmake.Generate]
    public class GroomCookProject : CommonProject
    {
        public GroomCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "GroomCook";
        }

        // 役割(Docs/Design/Plugins.md §4)。
        public override ModuleRole Role => ModuleRole.Cook;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);    // Vector3f / RandomStream / Span
            conf.AddPrivateDependency<AssetProject>(target);  // ProductBlobBuilder(product の書き出し)
            conf.AddPrivateDependency<EngineProject>(target); // GroomProduct の定義(形式の真実はランタイム側。Cook → Game の向き)
        }
    }
}
