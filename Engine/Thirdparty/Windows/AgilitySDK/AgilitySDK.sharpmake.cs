using Sharpmake;
using System.Collections.Generic;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class AgilitySDKProject : CommonProject
    {
        public static readonly string AgilitySDKRootPath = @"[project.SharpmakeCsPath]/build/native";

        // D3D12SDKPath はアプリケーションの実行ファイルと同じディレクトリであってはなりません
        // @see https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/#subdirissue
        private const string D3D12SDKPath = "D3D12";

        public AgilitySDKProject()
        {
            // Windows 専用(D3D12 Agility SDK)。Linux クロスには含めない。
            AddTargets(CommonTarget.GetWin64Targets());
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

            conf.IncludeSystemPaths.Add(Path.Combine(AgilitySDKRootPath, "include"));
            string binDir = Path.Combine(AgilitySDKRootPath, "bin", "x64");


            conf.TargetCopyFilesToSubDirectory.Add(new KeyValuePair<string, string>(Path.Combine(binDir, "D3D12Core.dll"), D3D12SDKPath));
            
            if (target.Optimization != Optimization.Retail)
            {
                conf.TargetCopyFilesToSubDirectory.Add(new KeyValuePair<string, string>(Path.Combine(binDir, "d3d12SDKLayers.dll"), D3D12SDKPath));
                conf.TargetCopyFilesToSubDirectory.Add(new KeyValuePair<string, string>(Path.Combine(binDir, "D3D12Core.pdb"), D3D12SDKPath));
                conf.TargetCopyFilesToSubDirectory.Add(new KeyValuePair<string, string>(Path.Combine(binDir, "d3d12SDKLayers.pdb"), D3D12SDKPath));
            }
        }
    }
}