using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 変換閉包ハッシュ(ToolManifest.Compute)。決定性・宣言順非依存・各成分の変化検出・
    /// 実体が特定できないときの fail-loud(安定した誤キー=false hit を作らない)を固定する。
    /// </summary>
    public sealed class ToolManifestTests
    {
        [Fact]
        public void Compute_IsDeterministic_AndAnchorOrderInsensitive()
        {
            string a = ToolManifest.Compute([typeof(ToolManifest), typeof(AssetSerializer)], [], "c1");
            string b = ToolManifest.Compute([typeof(AssetSerializer), typeof(ToolManifest)], [], "c1");
            Assert.Equal(a, b); // アセンブリは名前順に正規化(宣言順に依存しない)
            Assert.StartsWith("tm:", a, StringComparison.Ordinal);
        }

        [Fact]
        public void EachTerm_ChangesHash()
        {
            string tool = Path.Combine(Path.GetTempPath(), $"zn_tm_{Guid.NewGuid():N}.bin");
            try
            {
                File.WriteAllBytes(tool, new byte[] { 1, 2, 3 });
                string baseline = ToolManifest.Compute([typeof(ToolManifest)], [tool], "c1");

                // アセンブリ追加(別アセンブリの型アンカー)。
                Assert.NotEqual(baseline,
                    ToolManifest.Compute([typeof(ToolManifest), typeof(ZenEditor.Mathematics.LinearColor)], [tool], "c1"));

                // 外部ツールの内容変更。
                File.WriteAllBytes(tool, new byte[] { 1, 2, 4 });
                Assert.NotEqual(baseline, ToolManifest.Compute([typeof(ToolManifest)], [tool], "c1"));
                File.WriteAllBytes(tool, new byte[] { 1, 2, 3 });

                // 内容スタンプの変更 / 削除。
                Assert.NotEqual(baseline, ToolManifest.Compute([typeof(ToolManifest)], [tool], "c2"));
                Assert.NotEqual(baseline, ToolManifest.Compute([typeof(ToolManifest)], [tool]));
            }
            finally
            {
                File.Delete(tool);
            }
        }

        [Fact]
        public void MissingToolFile_FailsLoud()
        {
            string missing = Path.Combine(Path.GetTempPath(), $"zn_tm_missing_{Guid.NewGuid():N}.bin");
            Assert.Throws<InvalidOperationException>(
                () => ToolManifest.Compute([typeof(ToolManifest)], [missing]));
        }
    }
}
