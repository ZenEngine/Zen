using System.IO;
using Sharpmake;

namespace Zen
{
    // UI レイアウトの cook(JSON → タグ付きバイナリ)を C ABI で公開する cooker DLL。
    // エディタ(C#)が UiLayoutCooker.cs から P/Invoke する。マークアップの意味論の真実は
    // C++ の TypeInfo なので、変換は必ずこの DLL を通す(C# で再実装しない)。
    [Sharpmake.Generate]
    public class UiLayoutCookHostProject : CommonProject
    {
        public UiLayoutCookHostProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "UiLayoutCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-UiLayoutCookHost.dll
            UseCookToolsTargetPath(conf, target);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // ウィジェットのリフレクション/ファクトリ/シリアライザ(UiCore)。ファイル IO は FileSystem。
            conf.AddPrivateDependency<UiCoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // 依存モジュール DLL(Debug)は各モジュールのビルドが binaries/tools へ自分で同期する
            // (Zen.CommonProject.ConfigureBinaryArtifacts)。ここで依存リストを手書きしない。
        }
    }
}
