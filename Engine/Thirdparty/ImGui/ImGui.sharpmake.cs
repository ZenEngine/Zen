using Sharpmake;

namespace Zen
{
    // Dear ImGui (v1.91.9b)。コアとWin32入力バックエンドのみをビルドする。
    // 描画バックエンドは自前RHI上に実装している(Ui/Private/ImGuiRenderer.cpp)。
    [Sharpmake.Generate]
    public class ImGuiProject : CommonProject
    {
        public ImGuiProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ImGui";
            SourceRootPath = @"[project.SharpmakeCsPath]";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Thirdparty";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]");

            // Unityビルドでのinclude順問題を避ける(imgui_internal.hの要求)。
            conf.Defines.Add("IMGUI_DEFINE_MATH_OPERATORS");
        }
    }
}
