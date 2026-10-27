using Sharpmake;

namespace Zen
{
    // cooked テクスチャ(.znasset)の形式定義 + 入出力。texcook(書き出し)/ ランタイム(読み込み)が共有する。
    // MeshCook の RenderMesh と同型(untagged payload + bulk)。
    [Sharpmake.Generate]
    public class TextureCookProject : CommonProject
    {
        public TextureCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "TextureCook";
        }

        // 役割(Docs/Design/Plugins.md §4)。
        public override ModuleRole Role => ModuleRole.Cook;

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);        // Guid / Span
            conf.AddPrivateDependency<AssetProject>(target);      // AssetFile(ZNAS, bulk)
            conf.AddPrivateDependency<FileSystemProject>(target); // Archive(BinaryWriter/Reader)

            // mip 生成(MipChain)は cook の主要コスト(2K で数百 ms)。Debug でも本 lib は速度最適化する
            // (Zen-TextureCookHost.dll / Fbx2AssetHost と同じ方針。CRT(/MDd)・IDL は変えないのでリンク互換)。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Inline.AnySuitable);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Intrinsic.Enable);
        }
    }
}
