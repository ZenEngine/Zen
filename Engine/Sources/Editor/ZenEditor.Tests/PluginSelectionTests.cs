using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Plugins;

namespace ZenEditor.Tests
{
    /// <summary>プラグインの解決結果・プロジェクトの選択・照合(Docs/Design/Plugins.md §3)。</summary>
    public class PluginSelectionTests
    {
        private const string ResolvedJson = """
            {
              "formatVersion": 1,
              "project": null,
              "plugins": [
                { "name": "XeSS", "enabled": true, "enabledBy": "default", "defaultEnabled": true, "directory": "Plugins/XeSS",
                  "platforms": [ "win64" ],
                  "modules": [ { "name": "XessUpscaler", "target": "Game" }, { "name": "ZenEditor.XeSS", "target": "Editor" } ] },
                { "name": "Ocean", "enabled": false, "enabledBy": "default", "defaultEnabled": false, "directory": "Plugins/Ocean",
                  "platforms": [ "win64" ], "modules": [ { "name": "ZenEditor.Ocean", "target": "Editor" } ] }
              ],
              "disabledDependencies": [
                { "requiredBy": "XeSS", "requiredByModule": "XessUpscaler", "requiredByPlugin": true, "plugin": "Ocean", "module": "OceanRuntime" }
              ]
            }
            """;

        private static ResolvedPlugins Parse() => ResolvedPlugins.Parse("E:/Zen/Engine", ResolvedJson);

        [Fact]
        public void Parse_ReadsPluginsModulesAndDisabledDependencies()
        {
            ResolvedPlugins resolved = Parse();

            Assert.Null(resolved.Project);
            Assert.Equal(new[] { "XeSS", "Ocean" }, resolved.Plugins.Select(p => p.Name));
            Assert.Equal(PluginModuleTarget.Editor, resolved.Plugins[0].Modules[1].Target);
            DisabledPluginDependency dependency = Assert.Single(resolved.DisabledDependencies);
            Assert.True(dependency.RequiredByPlugin);
            Assert.Equal("Ocean", dependency.Plugin);
        }

        [Fact]
        public void EnabledEditorModules_OnlyEnabledPlugins_ByConvention()
        {
            var modules = Parse().EnabledEditorModules().ToList();

            var (plugin, module, dll) = Assert.Single(modules); // Ocean は無効、XessUpscaler は Game
            Assert.Equal("XeSS", plugin.Name);
            Assert.Equal("ZenEditor.XeSS", module);
            Assert.Equal(Path.GetFullPath("E:/Zen/Engine/Plugins/XeSS/Binaries/Editor/ZenEditor.XeSS.dll"), dll);
        }

        [Fact]
        public void CompareWith_DefaultsMatch_ReportsDisabledDependencies()
        {
            PluginSelectionReport report = Parse().CompareWith(new Dictionary<string, bool>());

            Assert.Empty(report.Mismatches);
            Assert.Single(report.DisabledDependencies);
            Assert.Contains(report.Describe(), line => line.Contains("Ocean = true", StringComparison.Ordinal)
                && line.Contains("XeSS = false", StringComparison.Ordinal));
        }

        /// <summary>選択がビルドと違うなら、古い結果の依存関係では聞かない(まず生成し直す)。</summary>
        [Fact]
        public void CompareWith_SelectionDiffers_ReportsMismatchAndHidesDependencies()
        {
            PluginSelectionReport report = Parse().CompareWith(new Dictionary<string, bool> { ["XeSS"] = false, ["Nope"] = true });

            PluginSelectionMismatch mismatch = Assert.Single(report.Mismatches);
            Assert.Equal(("XeSS", false, true), (mismatch.Plugin, mismatch.Wanted, mismatch.Built));
            Assert.Equal(new[] { "Nope" }, report.UnknownPlugins);
            Assert.Empty(report.DisabledDependencies);
            Assert.False(report.IsConsistent);
        }

        [Fact]
        public void Apply_AddsTableWhenMissing_AndKeepsOtherContent()
        {
            string before = "# Zen project file (TOML)\nFileVersion = 1\n";

            string after = ProjectPluginSelection.Apply(before, "XeSS", false);

            Assert.Equal("# Zen project file (TOML)\nFileVersion = 1\n\n[Plugins]\nXeSS = false\n", after);
        }

        [Fact]
        public void Apply_ReplacesExistingEntry_AndAppendsNewOneInsideTheTable()
        {
            string before = "FileVersion = 1\r\n\r\n[Plugins]\r\nXeSS = true # 使う\r\n\r\n[Other]\r\nA = 1\r\n";

            string replaced = ProjectPluginSelection.Apply(before, "XeSS", false);
            string added = ProjectPluginSelection.Apply(replaced, "Ocean", true);

            Assert.Equal("FileVersion = 1\r\n\r\n[Plugins]\r\nXeSS = false\r\nOcean = true\r\n\r\n[Other]\r\nA = 1\r\n", added);
        }

        [Fact]
        public void ZenProject_ReadsPluginsTable()
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenPlug_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            string file = Path.Combine(dir, "P.znproj");
            File.WriteAllText(file, "FileVersion = 1\n\n[Plugins]\nXeSS = false\nOcean = true\nBad = \"x\"\n");

            Assert.True(ZenProject.TryLoad(file, out ZenProject project));
            Assert.Equal(new Dictionary<string, bool> { ["XeSS"] = false, ["Ocean"] = true }, project.Plugins);

            Directory.Delete(dir, recursive: true);
        }
    }
}
