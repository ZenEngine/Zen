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

        // 役割(Docs/Design/Plugins.md §4)。MeshDescriptor(オーサリング側のメッシュ)。
        public override ModuleRole Role => ModuleRole.Cook;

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
