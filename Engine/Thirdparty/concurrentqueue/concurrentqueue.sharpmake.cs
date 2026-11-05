using Sharpmake;

namespace Zen
{
    // moodycamel::ConcurrentQueue(ヘッダオンリー、Simplified BSD / Boost デュアルライセンス)。
    // ロックフリー MPMC キュー。ファイルは concurrentqueue.h / blockingconcurrentqueue.h / lightweightsemaphore.h
    // (+ internal/ のデバッグ用ヘッダ)のみを残し、tests/benchmarks/build 等は削除済み。
    //   - #include <concurrentqueue.h> / <blockingconcurrentqueue.h> の形で使う。
    //   - RTTI 無しでビルドできる。例外の有無はヘッダが自動判定する(エンジンは例外あり = MOODYCAMEL_EXCEPTIONS_ENABLED)。
    // 利用側は conf.AddPublicDependency<ConcurrentQueueProject>(target) で参照する。
    [Sharpmake.Export]
    public class ConcurrentQueueProject : CommonProject
    {
        public ConcurrentQueueProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "concurrentqueue";
            SourceRootPath = @"[project.SharpmakeCsPath]";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
            conf.IncludeSystemPaths.Add(@"[project.SharpmakeCsPath]");
        }
    }
}
