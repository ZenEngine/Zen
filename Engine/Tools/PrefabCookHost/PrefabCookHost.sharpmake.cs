using System.IO;
using Sharpmake;

namespace Zen
{
    // Prefab の cook(中間 JSON → タグ付きバイナリ)を C ABI で公開する cooker DLL。
    // エディタ(C#)が PrefabCooker.cs から P/Invoke する。
    //
    // cooked の意味論(fieldId・kind・継承順)の真実は C++ の TypeInfo ただ 1 つなので、変換は必ずこの DLL を通す。
    // Engine に依存するのは **コンポーネント型の reflection 登録**が要るため(TransformComponent 等を
    // 型名から生成してフィールドを流し込む)。描画には触らない = ヘッドレスで動く。
    [Sharpmake.Generate]
    public class PrefabCookHostProject : CommonProject
    {
        public PrefabCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "PrefabCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-PrefabCookHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // コンポーネント型(TransformComponent / StaticMeshComponent / Light…)の reflection 登録は Engine。
            conf.AddPrivateDependency<EngineProject>(target);
            // Engine 以外でコンポーネントを持つモジュール(型登録が cook に要る。PrefabCookHostApi.cpp の
            // EnsureComponentTypesRegistered と対。無いと ExposureEffect などを含むレベルの cook が「未知の型」で失敗する)
            conf.AddPrivateDependency<RenderIntegrationProject>(target);
            conf.AddPrivateDependency<CameraProject>(target);
            conf.AddPrivateDependency<NavigationIntegrationProject>(target);
            conf.AddPrivateDependency<WorldPartitionCookProject>(target); // レベルのセル分割(ZenPartitionLevel)
            conf.AddPrivateDependency<WorldPartitionProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<JsonProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // 依存モジュール DLL(Debug)は各モジュールのビルドが binaries/tools へ自分で同期する
            // (Zen.CommonProject.ConfigureBinaryArtifacts)。ここで依存リストを手書きしない。
        }
    }
}
