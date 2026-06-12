using Sharpmake;
using System;
using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class MeshProject : CommonProject
    {
        public MeshProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Mesh";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.AddPublicDependency<CoreProject>(target);

            ConfigureOptionalFbxSdk(conf, target);
        }

        private static void ConfigureOptionalFbxSdk(Configuration conf, CommonTarget target)
        {
            string fbxSdkRoot = Environment.GetEnvironmentVariable("ZEN_FBXSDK_DIR");
            if (string.IsNullOrEmpty(fbxSdkRoot))
                fbxSdkRoot = Environment.GetEnvironmentVariable("FBXSDK_DIR");

            if (string.IsNullOrEmpty(fbxSdkRoot))
            {
                conf.Defines.Add("ZEN_WITH_FBXSDK=0");
                return;
            }

            conf.Defines.Add("ZEN_WITH_FBXSDK=1");
            conf.IncludeSystemPaths.Add(Path.Combine(fbxSdkRoot, "include"));

            if (target.Platform != Platform.win64)
                return;

            string configDir = target.Optimization == Optimization.Debug ? "debug" : "release";
            string libDir = Path.Combine(fbxSdkRoot, "lib", "vs2022", "x64", configDir);

            conf.LibraryPaths.Add(libDir);
            conf.LibraryFiles.Add("libfbxsdk.lib");
            conf.LibraryFiles.Add("libxml2-md.lib");
            conf.LibraryFiles.Add("zlib-md.lib");
        }
    }
}
