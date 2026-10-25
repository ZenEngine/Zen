using Sharpmake;
using System.IO;

namespace Zen
{
    // .NET ホスティング API(nethost/hostfxr)。CoreCLR を in-process で起動する Scripting モジュールが使う。
    // 由来: Microsoft.NETCore.App.Host.win-x64 10.0.9(MIT)。hostfxr 本体は nethost が実行時に解決する
    // ため、リンクするのは nethost.lib のみ(nethost.dll を出力へコピー)。lib / dll は ZenDependencies が ZenDeps.json から
    // native/ へ取得する(git 管理はヘッダと本ファイルだけ)。
    [Sharpmake.Export]
    public class NetHostProject : CommonProject
    {
        public static readonly string NetHostRootPath = @"[project.SharpmakeCsPath]";

        public NetHostProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "NetHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            conf.IncludePaths.Add(Path.Combine(NetHostRootPath, "include"));

            if (target.Platform == Platform.win64)
            {
                conf.LibraryPaths.Add(Path.Combine(NetHostRootPath, "native"));
                conf.LibraryFiles.Add("nethost.lib");
                conf.TargetCopyFiles.Add(Path.Combine(NetHostRootPath, "native", "nethost.dll"));
            }
        }
    }
}
