using Sharpmake;
using System.Collections.Generic;
using System.IO;

[module: Sharpmake.Include("Zen.*.sharpmake.cs")]
[module: Sharpmake.Include("Sources/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Tools/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Thirdparty/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Thirdparty/*/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Shaders/*.sharpmake.cs")]

namespace Zen
{
    public static class Globals
    {
        public static string RootDirectory;
        public static string IntermediateDirectory { get { return Path.Combine(RootDirectory, "Intermediate"); } }
        public static string OutputDirectory { get { return Path.Combine(RootDirectory, "Binaries"); } }

        public static string ShaderCompilerInstallPath = "";

    }

    public class Arguments
    {
        public bool DisableUnity = false;

        [CommandLine.Option("disableunity", @"/disableunity")]
        public void DisableUnityBuild()
        {
            DisableUnity = true;
        }
    }

    public static class Main
    {
        private static void ConfigureRootDirectory()
        {
            FileInfo fileInfo = Util.GetCurrentSharpmakeFileInfo();
            Globals.RootDirectory = Util.SimplifyPath(fileInfo.DirectoryName);
        }

        private static void ConfigureAutoCleanup()
        {
            Util.FilesAutoCleanupActive = true;
            Util.FilesAutoCleanupDBPath = Path.Combine(Globals.IntermediateDirectory, "sharpmake");

            if (!Directory.Exists(Util.FilesAutoCleanupDBPath))
                Directory.CreateDirectory(Util.FilesAutoCleanupDBPath);
        }

        public static readonly Arguments Arguments = new ();

        [Sharpmake.Main]
        public static void SharpmakeMain(Sharpmake.Arguments arguments)
        {
            CommandLine.ExecuteOnObject(Arguments);

            ConfigureRootDirectory();
            ConfigureAutoCleanup();

            string shaderCompilerExePath = Util.PathGetAbsolute(Globals.RootDirectory, @"binaries\tools");
            Globals.ShaderCompilerInstallPath = Path.Combine(shaderCompilerExePath, "slangc.exe");

            KitsRootPaths.SetUseKitsRootForDevEnv(DevEnv.vs2026, KitsRootEnum.KitsRoot10, Options.Vc.General.WindowsTargetPlatformVersion.v10_0_26100_0);
            arguments.Generate<ZenSolution>();
        }
    }
}