using Sharpmake;
using System.IO;

namespace Zen
{
    // bc7e(Intel ISPC 製 BC7 エンコーダ)プレビルド。win64 のみ。Debug=/MDd, Release=/MD。
    // 公開 API は ISPC 生成ヘッダ bc7e_ispc.h(namespace ispc::bc7e_*)。利用側は <bc7e_ispc.h>。
    // 注意: Engine 既存の bc7enc_rdo(Geldreich 版・別物)とは別ライブラリ。
    [Sharpmake.Export]
    public class Bc7eProject : CommonProject
    {
        public static readonly string Bc7eRootPath = @"[project.SharpmakeCsPath]";

        public Bc7eProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "bc7e";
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

            conf.IncludeSystemPaths.Add(Path.Combine(Bc7eRootPath, "include"));

            string variant = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(Bc7eRootPath, "lib", "win64", variant));
            conf.LibraryFiles.Add("bc7e.lib");
        }
    }
}
