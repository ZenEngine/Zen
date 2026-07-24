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

            EnableSharedPch(conf);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.SourceFilesBuildExcludeRegex.Add(@"[\\/]Tests[\\/]");

            conf.AddPublicDependency<CoreProject>(target);

            // PNG デコード(PngDecoder)。libpng はプレビルド静的 lib(zlib は libpng 側から伝播)。
            conf.AddPrivateDependency<LibpngProject>(target);
            // Radiance HDR デコード(HdrDecoder)。stb_image 単体ヘッダ(実装は HdrDecoder.cpp で 1 回展開)。
            conf.AddPrivateDependency<StbProject>(target);
            // EXR デコード(ExrDecoder)。OpenEXR は例外を使うため、例外有効の静的 lib(ImageExr)へ隔離。
            conf.AddPrivateDependency<ImageExrProject>(target);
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
