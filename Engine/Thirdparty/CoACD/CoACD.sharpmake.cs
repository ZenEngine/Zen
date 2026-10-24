using Sharpmake;
using System.IO;

namespace Zen
{
    // CoACD(近似凸分解・MIT)プレビルト静的ライブラリ。StaticMesh の simple コリジョン
    // (凸包群)生成に使う。**エディタ側ツール(Zen-MeshCookHost)専用** — ランタイムはリンクしない。
    //
    // ZenThirdparty の CMake フロー(Tools/BuildThirdparty.ps1 の CoACD)でソースからビルドする:
    //   - CoACD 1.0.9 + 3rd/cdt(Packages/CoACD)。WITH_3RD_PARTY_LIBS=ON(上流の既定)= openvdb 前処理入り。
    //     非多様体メッシュ(開いた境界・めり込み)を preprocess "auto" がボクセル化して水密に作り直す。
    //   - 依存: openvdb 8.2.0(MPL-2.0)・oneTBB 2022.0.0(Apache-2.0)・spdlog 1.15.3(MIT)・CDT(MPL-2.0)・
    //     zlib 1.2.11・boost 1.81.0(BSL-1.0。公式の配布 zip をハッシュで固定して取得)。
    //   - lib/win64/<variant>/CoACD.lib … 依存を全部まとめた 1 本(lib.exe /OUT)。debug=/MTd、release=/MT。
    //     同じ場所の tbb12(_debug).lib / libboost_*.lib は、ヘッダの #pragma comment(lib) が名前で引くために置いている。
    //
    // 利用側の注意: CoACD は例外を投げる(利用 TU は /EHsc + catch。MeshCookHost 参照)。
    // lib が巨大(300MB 級)なのは openvdb / TBB 同梱のため — ランタイムには一切リンクしないこと。
    [Sharpmake.Export]
    public class CoAcdProject : CommonProject
    {
        public static readonly string CoAcdRootPath = @"[project.SharpmakeCsPath]";

        public CoAcdProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "CoACD";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);

            conf.IncludeSystemPaths.Add(Path.Combine(CoAcdRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(CoAcdRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("CoACD.lib");
        }
    }
}
