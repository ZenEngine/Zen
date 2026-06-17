using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class PixProject : CommonProject
    {
        public static readonly string PixRootPath = @"[project.SharpmakeCsPath]";

        public PixProject()
        {
            // Windows 専用(D3D12/PIX)。Linux クロスには含めない。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "Pix";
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

            if (target.Optimization != Optimization.Retail)
            {
                conf.IncludeSystemPaths.Add(Path.Combine(PixRootPath, "Include", "WinPixEventRuntime"));

                // 依存プロジェクト側でもPIXイベントを有効化する。
                conf.Defines.Add("USE_PIX");
                conf.ExportDefines.Add("USE_PIX");

                string binDir = Path.Combine(PixRootPath, "bin", "x64");

                conf.LibraryPaths.Add(binDir);
                conf.LibraryFiles.Add("WinPixEventRuntime.lib");
                // UWPは対応していない。
                //conf.LibraryFiles.Add("WinPixEventRuntime_UAP.lib");


                conf.TargetCopyFiles.Add(Path.Combine(binDir, "WinPixEventRuntime.dll"));
                // UWPは対応していない。
                //conf.TargetCopyFiles.Add(Path.Combine(binDir, "WinPixEventRuntime_UAP.dll"));
            }
        }
    }
}