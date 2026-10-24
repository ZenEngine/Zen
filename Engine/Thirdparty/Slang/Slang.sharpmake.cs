using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class SlangProject : CommonProject
    {
        public static readonly string SlangRootPath = @"[project.SharpmakeCsPath]";

        public SlangProject()
        {
            // シェーダコンパイラ(Windows ツール)。NullRHI の Linux ビルドはシェーダを消費しないため含めない。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "Slang";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            conf.IncludePaths.Add(Path.Combine(SlangRootPath, "include"));

            if (target.Platform == Platform.win64)
            {
                string libDir = Path.Combine(SlangRootPath, "lib");

                conf.LibraryPaths.Add(libDir);
                conf.LibraryFiles.Add("slang.lib");
                conf.LibraryFiles.Add("slang-compiler.lib");

                string binDir = Path.Combine(SlangRootPath, "bin");
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "slang.dll"));
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "slang-compiler.dll"));
                // host-callable(CPU JIT)ターゲットの LLVM バックエンド。RendererTests が純関数を CPU 実行する
                // (Slang CPU ターゲットで単体テスト)ために必要。シェーダコンパイラ側では未使用だが害はない。
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "slang-llvm.dll"));
            }
        }
    }
}