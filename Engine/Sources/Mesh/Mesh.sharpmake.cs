using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class MeshProject : CommonProject
    {
        public MeshProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Mesh";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            // ZnMesh は MeshDescriptor(純ドメイン)。ufbx 等の外部依存は持たない。
            // FBX 取り込みは Tools/Fbx2Asset(ZnMesh + ufbx に依存)が担当する。
            conf.AddPublicDependency<CoreProject>(target);
        }
    }
}
