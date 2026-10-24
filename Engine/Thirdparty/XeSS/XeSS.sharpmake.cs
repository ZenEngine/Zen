using Sharpmake;
using System.IO;

namespace Zen
{
    // Intel XeSS SDK(超解像のみ)。ZenDependencies が ZenDeps.json の "XeSS" パッケージを
    // Engine/Thirdparty/XeSS へ展開する(inc/xess/・lib/libxess.lib・bin/libxess.dll)。
    // libxess.dll は実行時に必要なので出力ディレクトリへコピーする。XeSS-FG / XeLL / DX11 / Vulkan は
    // パッケージ側で除外しており、必要になった時に ZenDeps.json の Filter と本ファイルを広げる。
    // 消費側には ZEN_WITH_XESS=1 を伝播する(Linux クロス / NullRHI では未定義 = XeSS コードをビルドしない)。
    [Sharpmake.Export]
    public class XeSSProject : CommonProject
    {
        public static readonly string XeSSRootPath = @"[project.SharpmakeCsPath]";

        public XeSSProject()
        {
            // Windows(D3D12)専用。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "XeSS";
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

            // #include <xess/xess_d3d12.h> の形で使う(SDK 同梱ヘッダの相対 include と一致させる)。
            conf.IncludeSystemPaths.Add(Path.Combine(XeSSRootPath, "inc"));

            conf.LibraryPaths.Add(Path.Combine(XeSSRootPath, "lib"));
            conf.LibraryFiles.Add("libxess.lib");

            conf.TargetCopyFiles.Add(Path.Combine(XeSSRootPath, "bin", "libxess.dll"));

            conf.ExportDefines.Add("ZEN_WITH_XESS=1");
        }
    }
}
