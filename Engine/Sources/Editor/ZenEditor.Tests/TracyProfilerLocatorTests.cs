using System;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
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
        public void ClientVersionMatchesTheVendoredHeader()
        {
            // 製品コードは定数で持つ(配布物に Thirdparty のソースがあるとは限らないため)。
            // その代わり、Thirdparty を更新して定数を直し忘れたらここで落ちる
            // = ユーザーに「要 v0.13.1」と嘘をつく前に気付ける。
            // テストは常にリポジトリ内で走る(出力先も Engine/Intermediate 配下)ので、ヘッダは必ずある。
            string header = FindVendoredVersionHeader()
                ?? throw new InvalidOperationException("Thirdparty/tracy/public/common/TracyVersion.hpp が見つからない");

            string text = File.ReadAllText(header);
            string Read(string name) => Assert.Single(
                Regex.Matches(text, $@"{name}\s*=\s*(\d+)").Select(m => m.Groups[1].Value));

            Assert.Equal($"{Read("Major")}.{Read("Minor")}.{Read("Patch")}", TracyProfilerLocator.ClientVersion);
        }

        private static string? FindVendoredVersionHeader()
        {
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string header = Path.Combine(dir.FullName, "Thirdparty", "tracy", "public", "common", "TracyVersion.hpp");
                if (File.Exists(header))
                {
                    return header;
                }
            }
            return null;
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
