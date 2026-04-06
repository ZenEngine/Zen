using Sharpmake;
using System.IO;

namespace Zen
{
    public static class ConfigurePriorities
    {
        public const int All = -75;
        public const int Platform = -50;
        public const int Optimization = -25;
        /*     SHARPMAKE DEFAULT IS 0     */
        public const int Blobbing = 25;
        public const int BuildSystem = 50;
        public const int Compiler = 75;
    }

    public abstract class CommonProject : Sharpmake.Project
    {
        protected CommonProject()
            : base(typeof(CommonTarget))
        {
            IsFileNameToLower = false;
            IsTargetFileNameToLower = false;
        }

        [ConfigurePriority(ConfigurePriorities.All)]
        [Configure]
        public virtual void ConfigureAll(Configuration conf, CommonTarget target)
        {
            conf.ProjectFileName = "[project.Name]_[target.Platform]";

            conf.ProjectPath = Path.Combine(Globals.IntermediateDirectory, @"ProjectFiles\[project.Name]");
            conf.IntermediatePath = Path.Combine(Globals.IntermediateDirectory, @"Obj\[target.DirectoryName]\[project.Name]");
            conf.TargetPath = Path.Combine(Globals.OutputDirectory, "[target.Platform]");

            conf.Output = Configuration.OutputType.Lib;

            conf.Options.Add(Options.Vc.Compiler.CppLanguageStandard.CPP20);
            if (DevEnv.VisualStudio.HasFlag(target.DevEnv))
            {
                conf.AdditionalCompilerOptions.Add("/utf-8");
            }
        }

        #region Optimizations
        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Debug)]
        public virtual void ConfigureDebug(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Debug;
        }

        [ConfigurePriority(ConfigurePriorities.Optimization)]
        [Configure(Optimization.Release)]
        public virtual void ConfigureRelease(Configuration conf, CommonTarget target)
        {
            conf.DefaultOption = Options.DefaultTarget.Release;
        }
        #endregion
    }
}