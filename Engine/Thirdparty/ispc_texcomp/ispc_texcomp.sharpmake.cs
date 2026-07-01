using Sharpmake;
using System.IO;

namespace Zen
{
    // ISPCTextureCompressor(Intel)プレビルド。BC1-7 / ASTC エンコーダ。win64 のみ。Debug=/MTd, Release=/MT。
    // 公開 API は ispc_texcomp.h(extern "C": CompressBlocksBC*, CompressBlocksASTC, GetProfile_* 等)。
    // 利用側は <ispc_texcomp.h>。
    [Sharpmake.Export]
    public class IspcTexcompProject : CommonProject
    {
        public static readonly string IspcTexcompRootPath = @"[project.SharpmakeCsPath]";

        public IspcTexcompProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "ispc_texcomp";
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

            conf.IncludeSystemPaths.Add(Path.Combine(IspcTexcompRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(IspcTexcompRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("ispc_texcomp.lib");
        }
    }
}
