
namespace Zen
{
    // 物理ランタイム(Jolt ラッパ)。エンジン非依存(Renderer と同じ立ち位置):
    // World/Entity は知らず、剛体シミュレーションとクエリだけを提供する。
    // JPH 型は Private に閉じ込め、公開ヘッダには出さない(Jolt の JPH_* define 整合を
    // 利用側へ波及させないため。ライブラリ側 define は Thirdparty/JoltPhysics 参照)。
    [Sharpmake.Generate]
    public class PhysicsProject : CommonProject
    {
        public PhysicsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Physics";
        }

        protected override string ModuleApiName => "PHYSICS";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // 公開ヘッダは zen 数学型(Vector3f/Quaternion)のみ使用。
            conf.AddPublicDependency<CoreProject>(target);
            // Jolt は .cpp のみ(公開ヘッダに JPH 型を出さない契約)。ExportDefines(JPH_*)は
            // private 依存でもこのプロジェクトのコンパイルへ届く。
            conf.AddPrivateDependency<JoltPhysicsProject>(target);
        }
    }
}
