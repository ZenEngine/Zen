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
        public const string D3D12SDKPath = "D3D12";

        // D3D12 ローダーが見るのは「プロセスの EXE」の D3D12SDKVersion/D3D12SDKPath エクスポートだけ
        // (DLL にあっても無視され inbox の D3D12 になる)。なので宣言は ZEN_IMPLEMENT_APPLICATION が全 EXE に
        // 展開し、値はここから全 win64 モジュールへ define で配る(CommonProject.ConfigureWin64)。
        // バージョンは展開済みパッケージ(ZenDeps.json が取得)の nuspec から取り、コピーする DLL と必ず一致させる。
        private static int _sdkVersion = 0;
        public static int SdkVersion
        {
            get
            {
                if (_sdkVersion != 0)
                {
                    return _sdkVersion;
                }
                string nuspec = Path.Combine(Globals.RootDirectory, @"Thirdparty\Windows\AgilitySDK\Microsoft.Direct3D.D3D12.nuspec");
                if (!File.Exists(nuspec))
                {
                    throw new Error("Agility SDK が展開されていません(先に Setup.bat): " + nuspec);
                }
                // <version>1.619.5</version> → D3D12SDKVersion は中央の 619。
                System.Text.RegularExpressions.Match match = System.Text.RegularExpressions.Regex.Match(
                    File.ReadAllText(nuspec), @"<version>\s*1\.(\d+)\.");
                if (!match.Success)
                {
                    throw new Error("Agility SDK の nuspec からバージョンを読めません: " + nuspec);
                }
                _sdkVersion = int.Parse(match.Groups[1].Value);
                return _sdkVersion;
            }
        }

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