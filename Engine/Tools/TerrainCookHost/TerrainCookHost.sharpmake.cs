using Sharpmake;

namespace Zen
{
    // 地形 cook 本体(TerrainAsset .znasset → cooked TerrainProduct)と、その同じ合成コードで作る
    // 「セクタ差分ライブ反映」(ProceduralLandscape.md §13.10)を C ABI で公開する cooker DLL
    // (binaries/tools/Zen-TerrainCookHost.dll)。
    // CLI の Zen-TerrainCooker.exe(Tools/TerrainCooker)は本 DLL の薄いラッパ。エディタ(C#)は
    // TerrainLiveDiff.cs から P/Invoke する(生成物レイヤーの変更を全体 cook なしで表示へ写す)。
    // TextureCookHost / MeshCookHost と同型。
    [Sharpmake.Generate]
    public class TerrainCookHostProject : CommonProject
    {
        public TerrainCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "TerrainCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-TerrainCookHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Private");
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]\Public");
            conf.ExportDefines.Add("ZEN_TERRAINCOOKHOST_DLL"); // 消費側は dllimport 宣言(Public/TerrainCookHost.h)
            conf.Defines.Add("ZEN_TERRAINCOOKHOST_EXPORTS");

            conf.AddPrivateDependency<TerrainCookProject>(target); // cooked 形式の書き出し + 純関数ビルド
            conf.AddPrivateDependency<ImageExrProject>(target);    // TerrainBuild(EXR デコード)の静的 lib
            conf.AddPrivateDependency<ImageProject>(target);       // TerrainBuild(PNG デコード)
            conf.AddPrivateDependency<AssetProject>(target);       // 入力 .znasset(payload/bulk)読み
            conf.AddPrivateDependency<CoreProject>(target);

            // 合成/距離場は Debug でも速度最適化する(ライブ反映の遅延に直結。CRT/IDL は変えないのでリンク互換)。
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Optimization.MaximizeSpeed);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Inline.AnySuitable);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.Intrinsic.Enable);
        }
    }
}
