using Sharpmake;

namespace Zen
{
    // stb単体ヘッダ(stb_image.h / stb_image_write.h)。実装は利用側が1つの.cppで
    // STB_IMAGE_WRITE_IMPLEMENTATION等を定義して展開する。ここではincludeパスのみ公開。
    [Sharpmake.Export]
    public class StbProject : CommonProject
    {
        public StbProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Stb";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");
        }
    }
}
