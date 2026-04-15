using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class AgilitySDKProject : CommonProject
    {
        public static readonly string AgilitySDKRootPath = @"[project.SharpmakeCsPath]/build/native";

        public AgilitySDKProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "AgilitySDK";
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

            conf.IncludePaths.Add(Path.Combine(AgilitySDKRootPath, "include"));
            string binDir = Path.Combine(AgilitySDKRootPath, "bin", "x64");

            conf.TargetCopyFiles.Add(Path.Combine(binDir, "D3D12Core.dll"));
            
            if (target.Optimization != Optimization.Retail || target.Optimization != Optimization.Profile)
            {
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "d3d12SDKLayers.dll"));
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "D3D12Core.pdb"));
                conf.TargetCopyFiles.Add(Path.Combine(binDir, "d3d12SDKLayers.pdb"));
            }
        }
    }
}