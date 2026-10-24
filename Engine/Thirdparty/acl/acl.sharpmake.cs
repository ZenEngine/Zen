using Sharpmake;

namespace Zen
{
    // ACL(Animation Compression Library)2.1.0。ヘッダオンリー。依存する Realtime Math(rtm 2.2.0)も
    // 同じ include/ に同梱している(include/acl, include/rtm)ので #include <acl/...> / <rtm/...> で使う。
    //   - 既定ではアサート無効。有効化する場合は利用側で ACL_ON_ASSERT_ABORT 等を定義する
    //     (ACL_ON_ASSERT_THROW は Engine の _HAS_EXCEPTIONS=0 と相性が悪いので使わない)。
    //   - 圧縮統計の SJSON 出力(ACL_USE_SJSON)は sjson-cpp を同梱していないため使えない。
    [Sharpmake.Export]
    public class AclProject : CommonProject
    {
        public AclProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "acl";
            SourceRootPath = @"[project.SharpmakeCsPath]";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
            conf.IncludeSystemPaths.Add(@"[project.SharpmakeCsPath]/include");
        }
    }
}
