using Sharpmake;
using System.IO;

namespace Zen
{
    // CoACD(近似凸分解・MIT)プレビルト静的ライブラリ。StaticMesh の simple コリジョン
    // (凸包群)生成に使う。**エディタ側ツール(Zen-MeshCookHost)専用** — ランタイムはリンクしない。
    //
    // ビルド構成(再ビルド時はこの条件を再現すること):
    //   - ソース: github.com/SarahWeiii/CoACD @ main(2026-07 取得)+ 3rd/cdt submodule
    //   - **WITH_3RD_PARTY_LIBS=1(上流 CMake 既定)= openvdb 前処理入り**。非多様体メッシュ
    //     (開いた境界/めり込み=ゲームメッシュの通常形)を preprocess "auto" がボクセル化→水密再構築する。
    //   - lib は依存を全部マージ済みの 1 本(lib.exe /OUT):
    //       coacd + libopenvdb(v8.2.0) + tbb12(oneTBB v2022.0 静的) + spdlog(v1.15.3 へ差し替え=
    //       上流ピンの旧 fmt が最新 MSVC の Debug で stdext 死するため) + boost_iostreams/random(1.81) + zlibstatic
    //   - CMake: -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>"(/MT・/MTd)
    //     -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    //     -DFETCHCONTENT_SOURCE_DIR_SPDLOG=<spdlog v1.15.3 checkout>、VS2026 x64。
    //     (この環境では git に http.sslBackend=schannel、cmake DL に CMAKE_TLS_VERIFY=0 が必要だった)
    //
    // 利用側の注意: CoACD は例外を投げる(利用 TU は /EHsc + catch。MeshCookHost 参照)。
    // lib が巨大(300MB 級)なのは openvdb/TBB 同梱のため — エディタツール(Zen-MeshCookHost)専用で
    // ランタイムには一切リンクしないこと。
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
