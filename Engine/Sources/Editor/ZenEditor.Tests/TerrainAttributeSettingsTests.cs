using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Settings;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 地形の属性表 = プロジェクト設定(<see cref="TerrainAttributeSettings"/> → <c>Config/Terrain.toml</c>)。
    /// ID は TOML に残る(改名しても変わらない)・無ければ既定表・通らない表は理由を返す。
    /// </summary>
    public sealed class TerrainAttributeSettingsTests : IDisposable
    {
        private readonly string _configDir = Path.Combine(Path.GetTempPath(), "zen-terrain-attr-" + Guid.NewGuid().ToString("N"));

        public void Dispose()
        {
            if (Directory.Exists(_configDir))
            {
                Directory.Delete(_configDir, recursive: true);
            }
        }

        private ConfigService Config() =>
            new(ConfigService.ProjectFileOf(_configDir, typeof(TerrainAttributeSettings)), projectConfigDir: _configDir);

        [Fact]
        public void NoFile_IsTheDefaultTable()
        {
            TerrainAttributeTable table = TerrainAttributes.Load(_configDir, out string error);
            Assert.Equal(string.Empty, error);
            Assert.Equal(TerrainAttributeTable.CreateDefault().Attributes.Select(a => a.Name), table.Attributes.Select(a => a.Name));
        }

        [Fact]
        public void SavedTable_RoundTripsThroughToml_KeepingIdsAcrossRename()
        {
            var flow = new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 2, Default = 128, Description = "流れ" };
            var density = new TerrainAttribute { Name = "Density", Slot = 0 };
            Guid flowId = flow.Id;
            var settings = new TerrainAttributeSettings();
            settings.Attributes.Clear();
            settings.Attributes.Add(density);
            settings.Attributes.Add(flow);
            Config().Save(settings);
            Assert.True(File.Exists(Path.Combine(_configDir, "Terrain.toml")));

            TerrainAttributeTable loaded = TerrainAttributes.Load(_configDir, out string error);
            Assert.Equal(string.Empty, error);
            Assert.Equal(new[] { "Density", "Flow" }, loaded.Attributes.Select(a => a.Name));
            TerrainAttribute back = loaded.Attributes[1];
            Assert.Equal((TerrainAttributeKind.Vector2, 2, 128, "流れ"), (back.Kind, back.Slot, back.Default, back.Description));
            Assert.Equal(flowId, back.Id);

            // 改名しても ID は保存された値のまま(名前から作り直さない)。
            back.Name = "Water";
            settings.Attributes[1] = back;
            Config().Save(settings);
            Assert.Equal(flowId, TerrainAttributes.Load(_configDir, out _).Attributes[1].Id);
        }

        [Fact]
        public void IdOfATableWithoutIds_IsDerivedFromTheName()
        {
            // ID の無い表(既定表・手書き)は名前から決定的に作る(Sandbox の表を TOML へ移したときの ID と同じ規則)。
            Assert.Equal(Guid.Parse("88553cc1-48ac-7433-0e86-dd31eee54aa9"), TerrainAttribute.NameGuid("Density"));
        }

        [Fact]
        public void InvalidTable_ReportsWhy()
        {
            var settings = new TerrainAttributeSettings();
            settings.Attributes.Clear();
            settings.Attributes.Add(new TerrainAttribute { Name = "A", Slot = 0 });
            settings.Attributes.Add(new TerrainAttribute { Name = "B", Slot = 0 }); // スロットが重なる
            Config().Save(settings);

            TerrainAttributes.Load(_configDir, out string error);
            Assert.False(string.IsNullOrEmpty(error));
        }
    }
}
