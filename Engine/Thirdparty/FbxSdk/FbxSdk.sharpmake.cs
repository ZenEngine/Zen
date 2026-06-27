using Sharpmake;
using System.IO;

namespace Zen
{
    // Autodesk FBX SDK(静的 /MD リンク)。ZenDependencies が Engine/Thirdparty/FbxSdk へ
    // 配置する(include/ と lib/x64/{debug,release}/)。FBX 依存はこれを参照するモジュールだけに隔離する
    // (= Tools/Fbx2Asset のみ)。ZnMesh 本体には依存させない。
    [Sharpmake.Export]
    public class FbxSdkProject : CommonProject
    {
        public static readonly string FbxSdkRootPath = @"[project.SharpmakeCsPath]";

        public FbxSdkProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "FbxSdk";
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

            conf.IncludeSystemPaths.Add(Path.Combine(FbxSdkRootPath, "include"));

            string config = target.Optimization == Optimization.Debug ? "debug" : "release";
            conf.LibraryPaths.Add(Path.Combine(FbxSdkRootPath, "lib", "x64", config));

            // 静的リンク(/MT, 静的CRT): エンジンの RuntimeLibrary(/MT,/MTd)に合わせる。
            conf.LibraryFiles.Add("libfbxsdk-mt.lib");
            conf.LibraryFiles.Add("libxml2-mt.lib");
            conf.LibraryFiles.Add("zlib-mt.lib");

            // 静的 FBX を使う(動的なら FBXSDK_SHARED を定義する)。消費側に ZEN_WITH_FBXSDK=1 を伝播。
            conf.ExportDefines.Add("ZEN_WITH_FBXSDK=1");
        }
    }
}
