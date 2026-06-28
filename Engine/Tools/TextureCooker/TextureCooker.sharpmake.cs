using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class TextureCookerProject : CommonProject
    {
        public TextureCookerProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "TextureCooker";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tools";
            conf.Output = Configuration.OutputType.Exe;
            UseHostToolsTargetPath(conf);
            conf.AddPrivateDependency<CxxoptsProject>(target);
            conf.AddPrivateDependency<Bc7EncRdoProject>(target);
            conf.AddPrivateDependency<TextureCookProject>(target); // cooked 形式の書き出し
            conf.AddPrivateDependency<AssetProject>(target);        // 入力 .znasset(bulk ピクセル)読み
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
