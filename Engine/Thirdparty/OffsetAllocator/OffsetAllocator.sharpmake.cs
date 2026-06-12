using Sharpmake;

namespace Zen
{
    // Sebastian AaltonenのOffsetAllocator (bin-basedのO(1)サブアロケータ)。
    // RHIのGPUヒープ時分割(トランジェントリソースのエイリアシング)に使用する。
    [Sharpmake.Generate]
    public class OffsetAllocatorProject : CommonProject
    {
        public OffsetAllocatorProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "OffsetAllocator";
            SourceRootPath = @"[project.SharpmakeCsPath]";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Thirdparty";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");
        }
    }
}
