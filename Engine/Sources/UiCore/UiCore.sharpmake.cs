using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class UiCoreProject : CommonProject
    {
        public UiCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "UiCore";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "UICORE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            EnableSharedPch(conf);

            conf.AddPublicDependency<CoreProject>(target);
            // 入力イベント型(InputTypes/InputReply)のみ使用する。RHI/ImGui/Engine へは依存しない
            // (ウィジェットツリー・レイアウト・binding・アニメはヘッドレスでテスト可能に保つ)。
            conf.AddPublicDependency<AppCoreProject>(target);
            // マークアップ資産(ウィジェットツリー ⇔ JSON)。リフレクション駆動の構造化シリアライズ。
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<JsonProject>(target);
            // テキストスタック(FreeTypeFontProvider): ラスタライズ=FreeType、シェーピング=HarfBuzz(hb-ft)。
            // どちらもヘッドレス(RHI 非依存)なので UiCore に置き、UiCoreTests で実フォントを使って検証する。
            conf.AddPrivateDependency<FreetypeProject>(target);
            conf.AddPrivateDependency<HarfbuzzProject>(target);

            // ZenHeaderTool: ZNCLASS/ZNPROPERTY 等のマーカーから <Module>.generated.cpp を再生成する。
            string headerToolExe = Path.Combine(HostToolsTargetPath, "win64", "Zen-HeaderTool.exe");
            string sourcesRoot = Path.Combine(Globals.RootDirectory, "Sources");
            conf.EventPreBuild.Add("\"" + headerToolExe + "\" \"" + sourcesRoot + "\"");
        }
    }
}
