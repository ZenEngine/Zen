using Xunit;
using ZenEditor.App.Config;
using ZenEditor.App.Viewport;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ランタイムの起動引数の組み立て。GPU プロファイラは**排他**(ランタイムは引数から 1 つ選ぶ)なので、
    /// 設定と手書き引数が二重に効かないことを固定する。
    /// </summary>
    public class RuntimeLaunchConfigTests
    {
        private static string Build(RuntimeSettings settings) =>
            RuntimeLaunchConfig.BuildArguments(settings, hasProject: false, projectDir: "", scriptsDir: "", gameAssemblyFile: "");

        [Fact]
        public void NoneAddsNoProfilerArgument()
        {
            var settings = new RuntimeSettings();
            string arguments = Build(settings);
            Assert.DoesNotContain("attachPIX", arguments);
            Assert.DoesNotContain("--trace", arguments);
            Assert.Contains("--embedded", arguments); // エディタが必ず付ける分は残る
        }

        [Theory]
        [InlineData(RuntimeGpuProfiler.PIX, "--attachPIX")]
        [InlineData(RuntimeGpuProfiler.Tracy, "--trace=gpu")]
        public void SelectedProfilerIsAppended(RuntimeGpuProfiler profiler, string expected)
        {
            var settings = new RuntimeSettings { GpuProfiler = profiler };
            Assert.Contains(expected, Build(settings));
        }

        [Fact]
        public void PixAndTracyAreNeverBothRequested()
        {
            foreach (RuntimeGpuProfiler profiler in new[] { RuntimeGpuProfiler.None, RuntimeGpuProfiler.PIX, RuntimeGpuProfiler.Tracy })
            {
                string arguments = Build(new RuntimeSettings { GpuProfiler = profiler });
                Assert.False(arguments.Contains("attachPIX") && arguments.Contains("--trace"),
                    $"{profiler}: PIX と Tracy が同時に指定された({arguments})");
            }
        }

        [Fact]
        public void HandWrittenArgumentWins()
        {
            // 手書きで指定してある人の意図を壊さない(二重指定で「どちらが効くか」が読めなくなるのを防ぐ)。
            var settings = new RuntimeSettings
            {
                RuntimeArguments = "--attachPIX",
                GpuProfiler = RuntimeGpuProfiler.Tracy,
            };
            string arguments = Build(settings);
            Assert.Contains("--attachPIX", arguments);
            Assert.DoesNotContain("--trace", arguments);

            settings = new RuntimeSettings
            {
                RuntimeArguments = "--trace=cpu,gpu",
                GpuProfiler = RuntimeGpuProfiler.PIX,
            };
            arguments = Build(settings);
            Assert.Contains("--trace=cpu,gpu", arguments);
            Assert.DoesNotContain("attachPIX", arguments);
        }
    }
}
