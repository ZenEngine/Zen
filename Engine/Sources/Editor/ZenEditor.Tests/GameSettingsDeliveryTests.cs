using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.ScriptData;
using ZenEditor.ScriptData.Cook;
using ZenEditor.Settings;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 起動構成の届け方(Docs/Design/GameFramework.md §3)のエディタ側: レベル設定の拡張ブロブ・PIE への送信・
    /// プロジェクト設定の保存先(Config/Game.toml)と型参照の見せ方・スタンドアロン用の cook 産物。
    /// </summary>
    public sealed class GameSettingsDeliveryTests : IDisposable
    {
        private static readonly AssetId Experience = new(0xE1, 0x7);
        private static readonly AssetId OtherExperience = new(0xE2, 0x7);

        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenGameSettingsTests", Guid.NewGuid().ToString("N"));

        public GameSettingsDeliveryTests()
        {
            Directory.CreateDirectory(_dir);
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter()); // 本番は ContentModule が登録(冪等)
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { }
        }

        private sealed class FakeBridge : ISceneSyncBridge
        {
            public List<SceneSyncMessage> Sent { get; } = new();
            public event Action<SceneSyncMessage>? Received { add { } remove { } }
            public void Send(SceneSyncMessage message) => Sent.Add(message);
        }

        private sealed class FakeSource : IGameSettingsSource
        {
            public AssetId ProjectExperience { get; set; }
            public string ProjectDefaultRules { get; set; } = string.Empty;
            public event Action? Changed;
            public void Raise() => Changed?.Invoke();
        }

        private static EntityDocument NewLevel(LevelSettingsExtension extension, LevelAsset? asset = null) =>
            new(asset ?? new LevelAsset { Name = "L" }, new UndoRedoHistory(), new IEntityDocumentExtension[] { extension });

        // ===== レベル設定(拡張ブロブ) =====

        [Fact]
        public void LevelSettings_DefaultWritesNoBlob_AndValueRoundTrips()
        {
            var extension = new LevelSettingsExtension();
            EntityDocument document = NewLevel(extension);
            Assert.Null(extension.Capture(document)); // 既定のままならブロブを持たないレベルと同じ形

            Assert.True(extension.SetDefaultExperience(document, Experience));
            Assert.False(extension.SetDefaultExperience(document, Experience)); // 同値は何もしない
            byte[]? blob = extension.Capture(document);
            Assert.NotNull(blob);

            var asset = new LevelAsset { Name = "L" };
            asset.Extensions.Add(new DocumentExtensionRecord { Kind = LevelSettingsExtension.ExtensionKind, Data = blob! });
            Assert.Equal(Experience, LevelSettingsExtension.Read(asset).DefaultExperience);

            var reopened = new LevelSettingsExtension();
            EntityDocument again = NewLevel(reopened, asset);
            Assert.Equal(Experience, reopened.Get(again).DefaultExperience);
        }

        [Fact]
        public void LevelSettings_BlobReferenceIsVisibleToReferenceScanner()
        {
            // ZTFS で書くので、参照索引(参照ビューア・削除時の参照置換)が中の Experience を拾う。
            byte[] blob = LevelSettingsExtension.Encode(new LevelSettings { DefaultExperience = Experience });
            Assert.Contains(Experience, AssetReferenceScanner.ScanPayload(blob));
        }

        [Fact]
        public void LevelSettings_BrokenBlobOpensWithDefaults()
        {
            var asset = new LevelAsset { Name = "L" };
            asset.Extensions.Add(new DocumentExtensionRecord { Kind = LevelSettingsExtension.ExtensionKind, Data = new byte[] { 1, 2, 3 } });
            Assert.False(LevelSettingsExtension.Read(asset).DefaultExperience.IsValid);
        }

        // ===== PIE への送信 =====

        [Fact]
        public void Snapshot_SendsGameSettingsBeforeEndLoad()
        {
            var extension = new LevelSettingsExtension();
            EntityDocument document = NewLevel(extension);
            extension.SetDefaultExperience(document, Experience);
            var source = new FakeSource { ProjectExperience = OtherExperience, ProjectDefaultRules = "Game.MyRules" };
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge, levelSettings: extension, gameSettings: source);

            sync.Attach(document);

            int settingsIndex = bridge.Sent.FindIndex(static m => m is GameSettingsMsg);
            Assert.True(settingsIndex >= 0);
            Assert.IsType<EndLoadLevel>(bridge.Sent[settingsIndex + 1]); // End の直前(End 時点で揃っている)
            var message = (GameSettingsMsg)bridge.Sent[settingsIndex];
            Assert.Equal(Experience, message.LevelExperience);
            Assert.Equal(OtherExperience, message.ProjectExperience);
            Assert.Equal("Game.MyRules", message.ProjectDefaultRules);
        }

        [Fact]
        public void SettingsChanges_ResendFullState()
        {
            var extension = new LevelSettingsExtension();
            EntityDocument document = NewLevel(extension);
            var source = new FakeSource();
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge, levelSettings: extension, gameSettings: source);
            sync.Attach(document);
            bridge.Sent.Clear();

            extension.SetDefaultExperience(document, Experience);
            GameSettingsMsg level = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
            Assert.Equal(Experience, level.LevelExperience);

            bridge.Sent.Clear();
            source.ProjectDefaultRules = "Game.MyRules";
            source.Raise();
            GameSettingsMsg project = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
            Assert.Equal(Experience, project.LevelExperience); // 全状態の再送
            Assert.Equal("Game.MyRules", project.ProjectDefaultRules);

            // 同期していない別のドキュメントの変更は送らない。
            bridge.Sent.Clear();
            extension.SetDefaultExperience(NewLevel(extension), OtherExperience);
            Assert.Empty(bridge.Sent);
        }

        [Fact]
        public void NoSettingsSources_SendNothingExtra()
        {
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge);
            sync.Attach(NewLevel(new LevelSettingsExtension()));
            Assert.DoesNotContain(bridge.Sent, static m => m is GameSettingsMsg);
        }

        // ===== プロジェクト設定(Config/Game.toml) =====

        [Fact]
        public void ProjectSettings_SaveToProjectFile_NotUserLayer()
        {
            string userFile = Path.Combine(_dir, "Saved", "UserEditor.toml");
            string configDir = Path.Combine(_dir, "Config");
            var config = new ConfigService(userFile, projectConfigDir: configDir);
            var saved = new List<Type>();
            config.Saved += saved.Add;

            GameProjectSettings settings = config.Load<GameProjectSettings>();
            settings.DefaultExperience = new HardAssetId<ScriptDataAsset>(Experience);
            settings.DefaultGameRules = "Game.MyRules";
            config.Save(settings);

            Assert.Equal(new[] { typeof(GameProjectSettings) }, saved);
            Assert.True(File.Exists(Path.Combine(configDir, "Game.toml")));
            Assert.False(File.Exists(userFile)); // 個人の層には書かない(cook の結果が人によって変わらない)

            GameProjectSettings reloaded = new ConfigService(userFile, projectConfigDir: configDir).Load<GameProjectSettings>();
            Assert.Equal(Experience, reloaded.DefaultExperience.Value);
            Assert.Equal("Game.MyRules", reloaded.DefaultGameRules);
        }

        [Fact]
        public void ProjectSettings_WithoutProjectDir_FallBackToUserLayer()
        {
            string userFile = Path.Combine(_dir, "UserEditor.toml");
            var config = new ConfigService(userFile);
            GameProjectSettings settings = config.Load<GameProjectSettings>();
            settings.DefaultGameRules = "Game.MyRules";
            config.Save(settings);
            Assert.True(File.Exists(userFile));
        }

        [Fact]
        public void GameSettingsSource_ReloadsOnSave()
        {
            var config = new ConfigService(Path.Combine(_dir, "UserEditor.toml"), projectConfigDir: Path.Combine(_dir, "Config"));
            using var source = new GameSettingsSource(config);
            int changed = 0;
            source.Changed += () => changed++;

            config.Save(new GameProjectSettings { DefaultExperience = new HardAssetId<ScriptDataAsset>(Experience), DefaultGameRules = "Game.MyRules" });

            Assert.Equal(1, changed);
            Assert.Equal(Experience, source.ProjectExperience);
            Assert.Equal("Game.MyRules", source.ProjectDefaultRules);
        }

        [Fact]
        public void ProjectSettings_Schema_ShowsAssetPickerAndTypeReference()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(GameProjectSettings));
            Property experience = schema.Root.Fields.Single(static f => f.Name == nameof(GameProjectSettings.DefaultExperience));
            Assert.Equal(typeof(ScriptDataAsset).FullName, experience.Meta["AssetType"]);
            Property rules = schema.Root.Fields.Single(static f => f.Name == nameof(GameProjectSettings.DefaultGameRules));
            Assert.True(rules.Type.IsTypeReference);
            Assert.Equal(GameProjectSettings.GameRulesBaseTypeName, rules.Type.SubclassBaseName);
        }

        // ===== スタンドアロン用の cook 産物 =====

        [Fact]
        public void ProjectSettingsCook_FixedIdentity_HardImportOnExperience()
        {
            var settings = new GameProjectSettings { DefaultExperience = new HardAssetId<ScriptDataAsset>(Experience), DefaultGameRules = "Game.MyRules" };
            string path = ProjectSettingsCook.Write(settings, _dir);

            Assert.Equal(Path.Combine(_dir, "504e455a-4f52-314a-5345-5454494e4753" + AssetFile.Extension), path);
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Equal(ProjectSettingsCook.AssetId, header.AssetId);
            Assert.Equal(AssetTypeId.Hash("Zen.ProjectSettings"), header.AssetTypeId);
            Assert.True(header.IsProduct);
            AssetImport import = Assert.Single(header.Imports);
            Assert.Equal(Experience, import.Id);
            Assert.Equal(AssetRefKind.Hard, import.Kind);
        }

        [Fact]
        public void ProjectSettingsCook_NoExperience_NoImports()
        {
            ProjectSettingsCook.Build(new GameProjectSettings(), out IReadOnlyList<AssetId> dependencies);
            Assert.Empty(dependencies);
        }
    }
}
