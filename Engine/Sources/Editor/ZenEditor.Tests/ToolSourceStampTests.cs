using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ソース閉包スタンプ(EngineTools.ComputeToolSourceStamp)の検証。
    /// 「同一ソース → 同一スタンプ(場所・バイナリ非依存)」「内容変更 → 変化」「不整合 → null(フォールバック)」。
    /// </summary>
    public sealed class ToolSourceStampTests : IDisposable
    {
        private readonly string _root;

        public ToolSourceStampTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "ZenToolSourceStampTests_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { }
        }

        private string WriteTree(string name, string sourceA, string sourceB, long sourceTicks)
        {
            string root = Path.Combine(_root, name);
            Directory.CreateDirectory(Path.Combine(root, "sources"));
            File.WriteAllText(Path.Combine(root, "sources", "a.cpp"), sourceA);
            File.WriteAllText(Path.Combine(root, "sources", "b.h"), sourceB);
            var stamp = new DateTime(sourceTicks, DateTimeKind.Utc);
            File.SetLastWriteTimeUtc(Path.Combine(root, "sources", "a.cpp"), stamp);
            File.SetLastWriteTimeUtc(Path.Combine(root, "sources", "b.h"), stamp);
            string manifest = Path.Combine(root, "tool.stamp.json");
            File.WriteAllText(manifest,
                "{ \"tool\": \"tool.exe\", \"target\": \"win64|Debug|vs2026\"," +
                " \"files\": [ \"sources/a.cpp\", \"sources/b.h\" ] }");
            return root;
        }

        private static readonly long SourceTicks = new DateTime(2026, 1, 1, 0, 0, 0, DateTimeKind.Utc).Ticks;
        private static readonly long ToolTicks = SourceTicks + TimeSpan.TicksPerHour; // バイナリの方が新しい

        [Fact]
        public void SameSources_SameStamp_AcrossLocationsAndBinaries()
        {
            // 別ディレクトリ(=別マシン相当)でも、ソース内容が同じならスタンプは一致する。
            // バイナリ mtime(第3引数)は stale 判定にだけ使われ、値には影響しない。
            string rootA = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            string rootB = WriteTree("b", "int main(){}", "#pragma once", SourceTicks);

            string? stampA = EngineTools.ComputeToolSourceStamp(Path.Combine(rootA, "tool.stamp.json"), rootA, ToolTicks);
            string? stampB = EngineTools.ComputeToolSourceStamp(Path.Combine(rootB, "tool.stamp.json"), rootB, ToolTicks + 12345);

            Assert.NotNull(stampA);
            Assert.StartsWith("ss:", stampA);
            Assert.Equal(stampA, stampB);
        }

        [Fact]
        public void ChangedSource_ChangesStamp()
        {
            string rootA = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            string rootB = WriteTree("b", "int main(){ return 1; }", "#pragma once", SourceTicks);

            string? stampA = EngineTools.ComputeToolSourceStamp(Path.Combine(rootA, "tool.stamp.json"), rootA, ToolTicks);
            string? stampB = EngineTools.ComputeToolSourceStamp(Path.Combine(rootB, "tool.stamp.json"), rootB, ToolTicks);

            Assert.NotNull(stampA);
            Assert.NotNull(stampB);
            Assert.NotEqual(stampA, stampB);
        }

        [Fact]
        public void SourceNewerThanBinary_ReturnsNull()
        {
            // 編集後・再ビルド前(ソース mtime > バイナリ mtime)はソーススタンプが嘘になるので不成立。
            string root = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            Assert.Null(EngineTools.ComputeToolSourceStamp(
                Path.Combine(root, "tool.stamp.json"), root, SourceTicks - TimeSpan.TicksPerHour));
        }

        [Fact]
        public void MissingSource_ReturnsNull()
        {
            string root = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            File.Delete(Path.Combine(root, "sources", "b.h"));
            Assert.Null(EngineTools.ComputeToolSourceStamp(Path.Combine(root, "tool.stamp.json"), root, ToolTicks));
        }

        [Fact]
        public void CorruptManifest_ReturnsNull()
        {
            string root = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            File.WriteAllText(Path.Combine(root, "tool.stamp.json"), "{ not json ");
            Assert.Null(EngineTools.ComputeToolSourceStamp(Path.Combine(root, "tool.stamp.json"), root, ToolTicks));
        }

        /// <summary>
        /// ビルド構成(Debug / Profile)・ツールチェーン・プラットフォームはスタンプに入る = Debug のツールで cook した結果は Profile と
        /// 別の鍵になり混ざらない(/fp:fast のエンジンでは構成で cook の出力が変わる。EditorPerfMeasurement.md §9)。
        /// </summary>
        [Fact]
        public void BuildConfigurationToolchainAndPlatform_AllChangeTheStamp()
        {
            string root = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            string manifest = Path.Combine(root, "tool.stamp.json");
            string Stamp(string target)
            {
                File.WriteAllText(manifest,
                    "{ \"tool\": \"tool.exe\", \"target\": \"" + target + "\"," +
                    " \"files\": [ \"sources/a.cpp\", \"sources/b.h\" ] }");
                return EngineTools.ComputeToolSourceStamp(manifest, root, ToolTicks)!;
            }

            string debug = Stamp("win64|Debug|vs2026");
            Assert.NotEqual(debug, Stamp("win64|Profile|vs2026"));
            Assert.NotEqual(debug, Stamp("win64|Debug|vs2027"));
            Assert.NotEqual(debug, Stamp("linux|Debug|vs2026"));
        }

        [Fact]
        public void FileListOrderInManifest_DoesNotAffectStamp()
        {
            // 生成側はソート済みだが、キーの安定性は計算側のソートで保証される。
            string root = WriteTree("a", "int main(){}", "#pragma once", SourceTicks);
            string? sorted = EngineTools.ComputeToolSourceStamp(Path.Combine(root, "tool.stamp.json"), root, ToolTicks);

            File.WriteAllText(Path.Combine(root, "tool.stamp.json"),
                "{ \"tool\": \"tool.exe\", \"target\": \"win64|Debug|vs2026\"," +
                " \"files\": [ \"sources/b.h\", \"sources/a.cpp\" ] }");
            string? reversed = EngineTools.ComputeToolSourceStamp(Path.Combine(root, "tool.stamp.json"), root, ToolTicks);

            Assert.Equal(sorted, reversed);
        }
    }
}
