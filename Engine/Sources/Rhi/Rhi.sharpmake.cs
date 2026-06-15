
using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class RhiProject : CommonProject
    {
        public RhiProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Rhi";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "RHI";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<OffsetAllocatorProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);

        }

        public override void ConfigureDirectX12(Configuration conf, CommonTarget target)
        {
            base.ConfigureDirectX12(conf, target);

            conf.AddPublicDependency<AgilitySDKProject>(target);
            conf.AddPublicDependency<PixProject>(target);
            conf.LibraryFiles.Add("d3d12.lib");
            conf.LibraryFiles.Add("dxgi.lib");
            conf.LibraryFiles.Add("dxguid.lib");
        }
    }
}
