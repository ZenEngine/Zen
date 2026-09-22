using System;
using System.IO;
using Xunit;
using ZenEditor.App.Config;
using ZenEditor.App.Viewport;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Tracy GUI の解決。**誤設定を黙って探索へ落とさない**ことが要点
    /// (落とすと「指定したのに違う版が起動して繋がらない」が起きる)。
    /// </summary>
    public class TracyProfilerLocatorTests
    {
        [Fact]
        public void ConfiguredPathIsUsed()
        {
            string exe = Path.Combine(Path.GetTempPath(), $"tracy-profiler-{Guid.NewGuid():N}.exe");
            File.WriteAllBytes(exe, Array.Empty<byte>());
            try
            {
                var result = TracyProfilerLocator.Resolve(new RuntimeSettings { TracyProfilerExe = exe });
                Assert.True(result.Found);
                Assert.Equal(Path.GetFullPath(exe), result.ExePath);
            }
            finally
            {
                File.Delete(exe);
            }
        }

        [Fact]
        public void MissingConfiguredPathIsAnError()
        {
            string exe = Path.Combine(Path.GetTempPath(), $"tracy-missing-{Guid.NewGuid():N}.exe");
            var result = TracyProfilerLocator.Resolve(new RuntimeSettings { TracyProfilerExe = exe });

            Assert.False(result.Found);
            Assert.Contains(exe, result.ExePath + result.Reason); // どのパスが駄目だったか言う
        }

        [Fact]
        public void EmptySettingFallsBackToSearchAndNeverThrows()
        {
            // 探索の当たり外れは環境依存(GUI は同梱していない)。外れても例外ではなく理由付きの失敗。
            var result = TracyProfilerLocator.Resolve(new RuntimeSettings());

            if (result.Found)
            {
                Assert.True(File.Exists(result.ExePath));
            }
            else
            {
                Assert.NotEmpty(result.Reason);
            }
        }
    }
}
