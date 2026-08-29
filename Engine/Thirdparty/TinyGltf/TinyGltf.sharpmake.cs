using Sharpmake;

namespace Zen
{
    // tinygltf v3(C 実装: tiny_gltf_v3.h/.c + tinygltf_json_c.h)。実装は利用側が 1 つの TU で
    // tiny_gltf_v3.c を include して展開する(v3 は画像をデコードしない — bytes 取り出しは利用側)。
    // ここでは include パスのみ公開。
    [Sharpmake.Export]
    public class TinyGltfProject : CommonProject
    {
        public TinyGltfProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "TinyGltf";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");
        }
    }
}
