using System;
using System.IO;
using Xunit;
using ZenEditor.CLI.Handlers;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ネイティブの構成(ランタイム / cook 用ツール。どちらも既定 Profile で独立に選ぶ)と、cook の決定性検査の部品
    /// (EditorPerfMeasurement.md §9)。EngineTools の構成(プロセス全体の静的な状態)を書き換えるので EditorPaths のコレクション
    /// (並列実行しない)に入れる。
    /// </summary>
    [Collection("EditorPaths")]
    public sealed class NativeConfigurationTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenNativeConfigurationTests_" + Guid.NewGuid().ToString("N"));

        public void Dispose()
        {
            EngineTools.SetConfiguredNativeConfiguration(NativeConfiguration.Profile);
            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Profile);
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        /// <summary>ランタイムを Debug にしても cook 用ツールは Profile のまま(cook し直さない。UE の DebugGame Editor と同じ考え)。</summary>
        [Fact]
        public void RuntimeAndCookToolsConfigurationsAreIndependent()
        {
            EngineTools.SetConfiguredNativeConfiguration(NativeConfiguration.Debug);
            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Profile);

            Assert.Equal(NativeConfiguration.Debug, EngineTools.NativeConfiguration);
            Assert.Equal("debug", EngineTools.NativeConfigurationFolder);
            Assert.Equal(NativeConfiguration.Profile, EngineTools.CookToolsConfiguration);
            if (EngineTools.ToolsDir is { } tools)
            {
                Assert.Equal(Path.Combine(tools, "profile"), EngineTools.CookToolsDir);
            }

            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Debug); // cooker を追うときだけ
            Assert.Equal(EngineTools.ToolsDir, EngineTools.CookToolsDir); // Debug = binaries/tools(従来の置き場)
        }

        /// <summary>
        /// 構成の名前(zen.exe の <c>--cook-tools-config</c> の値)の読み取り。フォルダ名と往復し、知らない名前は false
        /// (呼び出し側が黙って既定に戻さず失敗させる)。
        /// </summary>
        [Fact]
        public void ConfigurationNames_RoundTripAndRejectUnknownNames()
        {
            foreach (NativeConfiguration configuration in new[] { NativeConfiguration.Debug, NativeConfiguration.Profile })
            {
                Assert.True(EngineTools.TryParseConfiguration(EngineTools.FolderOf(configuration), out NativeConfiguration parsed));
                Assert.Equal(configuration, parsed);
            }
            Assert.True(EngineTools.TryParseConfiguration(" Debug ", out NativeConfiguration trimmed));
            Assert.Equal(NativeConfiguration.Debug, trimmed);

            Assert.False(EngineTools.TryParseConfiguration("release", out _));
            Assert.False(EngineTools.TryParseConfiguration(string.Empty, out _));
            Assert.False(EngineTools.TryParseConfiguration(null, out _));
        }

        [Fact]
        public void MissingToolMessage_NamesTheConfigurationAndHowToSwitch()
        {
            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Profile);
            string message = EngineTools.MissingToolMessage("Zen-MeshCookHost.dll");
            Assert.Contains("Profile", message, StringComparison.Ordinal);
            Assert.Contains(EngineTools.CookToolsConfigurationOption, message, StringComparison.Ordinal);
        }

        /// <summary>決定性検査の比較: product と CAS の実体だけを比べ、記録(.cookmanifest)は比べない。差・片側だけを報告する。</summary>
        [Fact]
        public void CookDeterminismComparison_ReportsDifferencesAndMissingFiles()
        {
            string debug = Path.Combine(_root, "debug");
            string profile = Path.Combine(_root, "profile");
            void Write(string root, string relative, string content)
            {
                string path = Path.Combine(root, relative);
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                File.WriteAllText(path, content);
            }
            Write(debug, "a" + AssetFile.Extension, "same");
            Write(profile, "a" + AssetFile.Extension, "same");
            Write(debug, "b" + AssetFile.Extension, "debug-bytes");
            Write(profile, "b" + AssetFile.Extension, "profile-bytes");
            Write(debug, AssetCas.DirectoryName + "/c.bin", "blob");
            Write(profile, AssetCas.DirectoryName + "/c.bin", "blob");
            Write(debug, "only-debug" + AssetFile.Extension, "x");
            Write(debug, "a" + AssetFile.Extension + CookManifest.Extension, "manifest-debug");    // 比べない
            Write(profile, "a" + AssetFile.Extension + CookManifest.Extension, "manifest-profile"); // 比べない

            BenchCookDeterminismHandler.Comparison result = BenchCookDeterminismHandler.Compare(debug, profile);

            Assert.Equal(3, result.Compared); // a・b・cas/c
            Assert.Equal(new[] { "b" + AssetFile.Extension }, result.Mismatched);
            Assert.Equal(new[] { "only-debug" + AssetFile.Extension }, result.OnlyInDebug);
            Assert.Empty(result.OnlyInProfile);
        }
    }
}
