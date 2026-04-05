using Sharpmake;

[module: Sharpmake.Include("Zen.*.sharpmake.cs")]
[module: Sharpmake.Include("Tools/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Thirdparty/*/*.sharpmake.cs")]

namespace Zen
{
    public static class Main
    {
        [Sharpmake.Main]
        public static void SharpmakeMain(Sharpmake.Arguments arguments)
        {
            KitsRootPaths.SetUseKitsRootForDevEnv(DevEnv.vs2026, KitsRootEnum.KitsRoot10, Options.Vc.General.WindowsTargetPlatformVersion.v10_0_22621_0);
            arguments.Generate<ZenSolution>();
        }
    }
}