using Sharpmake;
using System.IO;

namespace Zen
{
    // AMD FSR SDK 2.3.0(FidelityFX)アップスケーラ。ZenDependencies が ZenDeps.json の "FidelityFX" パッケージを
    // Engine/Thirdparty/FidelityFX へ展開する(GitHub の v2.3.0 ソースアーカイブから Kits/FidelityFX の一部だけを抽出)。
    //   - api/include/       … ffx_api.h, ffx_api_types.h, ffx_api_loader.h, dx12/ffx_api_dx12.h(+ .hpp 版)
    //   - upscalers/include/ … ffx_upscale.h(+ .hpp 版)
    //     (上流のツリー構造のまま。ffx_upscale.h が "../../api/include/ffx_api.h" を相対 include するため平坦化できない)
    //   - signedbin/amd_fidelityfx_loader_dx12.lib … ffxCreateContext 等 5 関数のインポートライブラリ(CRT 非依存)
    //   - signedbin/amd_fidelityfx_loader_dx12.dll, amd_fidelityfx_upscaler_dx12.dll … 実行時に必要なので出力ディレクトリへコピーする
    //     (loader が同じディレクトリの upscaler DLL を読み込む。FSR 4(ML)/ 3.1 / 2 のプロバイダを内包)
    // FSR 4 は署名済み DLL 配布のみでソースビルドできないため、ZenThirdparty ではなくここで直接取得する。
    // framegeneration / denoiser / radiancecache の DLL はパッケージ側で除外しており、必要になった時に ZenDeps.json の Filter と本ファイルを広げる。
    //   - #include <ffx_api.h> / <dx12/ffx_api_dx12.h> / <ffx_upscale.h> の形で使う。
    //   - .hpp のヘルパ(ffx::CreateContext 等)は .lib リンク前提。ffx_api_loader.h で動的ロードする場合は _WINDOWS の定義が要る。
    // 消費側には ZEN_WITH_FSR=1 を伝播する(Linux クロス / NullRHI では未定義 = FSR コードをビルドしない)。
    // ライセンス: docs/license.md(バイナリ再配布許諾。ヘッダは MIT)。
    [Sharpmake.Export]
    public class FidelityFXProject : CommonProject
    {
        public static readonly string FidelityFXRootPath = @"[project.SharpmakeCsPath]";

        public FidelityFXProject()
        {
            // Windows(D3D12)専用。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "FidelityFX";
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

            conf.IncludeSystemPaths.Add(Path.Combine(FidelityFXRootPath, "api", "include"));
            conf.IncludeSystemPaths.Add(Path.Combine(FidelityFXRootPath, "upscalers", "include"));

            conf.LibraryPaths.Add(Path.Combine(FidelityFXRootPath, "signedbin"));
            conf.LibraryFiles.Add("amd_fidelityfx_loader_dx12.lib");

            conf.TargetCopyFiles.Add(Path.Combine(FidelityFXRootPath, "signedbin", "amd_fidelityfx_loader_dx12.dll"));
            conf.TargetCopyFiles.Add(Path.Combine(FidelityFXRootPath, "signedbin", "amd_fidelityfx_upscaler_dx12.dll"));

            conf.ExportDefines.Add("ZEN_WITH_FSR=1");
        }
    }
}
