namespace Zen
{
    [Sharpmake.Generate]
    public class ImageProject : CommonProject
    {
        public ImageProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Image";
        }

        protected override string ModuleApiName => "IMAGE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Tests[\\/]");

            conf.AddPublicDependency<CoreProject>(target);

            // PNG デコード(PngDecoder)。libpng はプレビルド静的 lib(zlib は libpng 側から伝播)。
            conf.AddPrivateDependency<LibpngProject>(target);
        }
    }

    [Sharpmake.Generate]
    public class ImageTestsProject : CommonProject
    {
        public ImageTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ImageTests";
            SourceRootPath = @"[project.SharpmakeCsPath]/Tests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Tests/Private");

            conf.AddPrivateDependency<ImageProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
