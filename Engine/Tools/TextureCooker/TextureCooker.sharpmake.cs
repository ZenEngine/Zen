using Sharpmake;

namespace Zen
{
    // Zen-TextureCooker.exe: Zen-TextureCookHost.dll の CLI ラッパ(引数解釈 + bulk 読み + ログ)。符号化本体は DLL 側。
    [Sharpmake.Generate]
    public class TextureCookerProject : CommonProject
    {
        public TextureCookerProject()
        {
            AddTargets(CommonTarget.GetWin64CookToolTargets()); // Debug + Profile(エディタの既定は Profile)
            Name = "TextureCooker";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseCookToolsTargetPath(conf, target);
            conf.AddPrivateDependency<CxxoptsProject>(target);
            conf.AddPrivateDependency<TextureCookHostProject>(target); // 符号化本体(Public/TextureCookHost.h + import lib)
            conf.AddPrivateDependency<ImageProject>(target);           // --cube / --decode-image: .hdr/.exr のデコード
            conf.AddPrivateDependency<AssetProject>(target);           // 入力 .znasset(bulk ピクセル)読み
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
