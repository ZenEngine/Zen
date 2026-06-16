
namespace Zen
{
    [Sharpmake.Generate]
    public class RenderCoreProject : CommonProject
    {
        public RenderCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderCore";
        }

        // Debug=DLL / 非Debug=モノリシックLib。
        protected override string ModuleApiName => "RENDERCORE";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RhiProject>(target);
            // RenderGraphResourcePool が public ヘッダで OffsetAllocator::Allocator を直接使う。
            // public=include伝播を維持、直接(immediate)依存=goesThroughDLLを回避しRenderCore自身がリンク。
            // Rhi 経由の推移はDLL境界(goesThroughDLL)で切れるので、使う本モジュールが直接宣言する。
            conf.AddPublicDependency<OffsetAllocatorProject>(target);
        }
    }
}