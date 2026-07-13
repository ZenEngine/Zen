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
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "UiLayoutCookHost";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Dll; // binaries/tools/Zen-UiLayoutCookHost.dll
            UseHostToolsTargetPath(conf);

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // ウィジェットのリフレクション/ファクトリ/シリアライザ(UiCore)。ファイル IO は FileSystem。
            conf.AddPrivateDependency<UiCoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);

            // モジュールは Debug で DLL なので、エディタが P/Invoke でこの DLL をロードするとき依存も
            // 同じディレクトリに要る(C# 側は SetDllDirectory(binaries/tools) しか張らない)。
            // ビルドの度にリンク相手そのものを上書きコピーする ── 古い snapshot が残ると、リンク時と
            // ロード時で別バージョンの Zen-Core を掴む(= 静かな ABI ずれ)ため。
            string moduleBinaries = Path.Combine(
                Globals.OutputDirectory,
                target.Platform.ToString(),
                target.Optimization.ToString().ToLowerInvariant());
            foreach (string module in new[] { "Zen-Core.dll", "Zen-FileSystem.dll", "Zen-Json.dll", "Zen-UiCore.dll" })
            {
                conf.EventPostBuild.Add(
                    $@"copy /Y ""{Path.Combine(moduleBinaries, module)}"" ""{HostToolsTargetPath}""");
            }
        }
    }
}
