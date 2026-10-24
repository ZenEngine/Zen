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
            public IReadOnlyList<CollisionChannelInfo> CollisionChannels { get; set; } = Array.Empty<CollisionChannelInfo>();
            public IReadOnlyList<CollisionPresetInfo> CollisionPresets { get; set; } = Array.Empty<CollisionPresetInfo>();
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

            Assert.True(extension.SetExperience(document, ExperienceChoice.Use, Experience));
            Assert.False(extension.SetExperience(document, ExperienceChoice.Use, Experience)); // 同値は何もしない
            byte[]? blob = extension.Capture(document);
            Assert.NotNull(blob);

            var asset = new LevelAsset { Name = "L" };
            asset.Extensions.Add(new DocumentExtensionRecord { Kind = LevelSettingsExtension.ExtensionKind, Data = blob! });
            LevelSettings read = LevelSettingsExtension.Read(asset);
            Assert.Equal(ExperienceChoice.Use, read.Experience);
            Assert.Equal(Experience, read.DefaultExperience);

            var reopened = new LevelSettingsExtension();
            EntityDocument again = NewLevel(reopened, asset);
            Assert.Equal(Experience, reopened.Get(again).ReferencedExperience);
        }

        [Fact]
        public void LevelSettings_ExplicitNoneIsPersisted_AndDropsTheAsset()
        {
            var extension = new LevelSettingsExtension();
            EntityDocument document = NewLevel(extension);
            extension.SetExperience(document, ExperienceChoice.Use, Experience);
            Assert.True(extension.SetExperience(document, ExperienceChoice.None, Experience));

            LevelSettings current = extension.Get(document);
            Assert.Equal(ExperienceChoice.None, current.Experience);
            Assert.False(current.DefaultExperience.IsValid); // 使わない参照をレベルに残さない
            Assert.False(current.ReferencedExperience.IsValid);

            byte[]? blob = extension.Capture(document);
            Assert.NotNull(blob); // 「構成なし」は既定(継承)ではないので書く
            Assert.DoesNotContain(Experience, AssetReferenceScanner.ScanPayload(blob!));
            Assert.Equal(ExperienceChoice.None, LevelSettingsExtension.Decode(blob)!.Experience);
        }

        [Fact]
        public void LevelSettings_BlobWithOnlyAnAssetReadsAsUse()
        {
            // 指定の欄を持つ前のブロブ(資産だけ)は「指定」として読む。
            byte[] legacy = LevelSettingsExtension.Encode(new LevelSettings { DefaultExperience = Experience });
            LevelSettings decoded = LevelSettingsExtension.Decode(legacy)!;
            Assert.Equal(ExperienceChoice.Use, decoded.Experience);
            Assert.Equal(Experience, decoded.ReferencedExperience);
        }

        [Fact]
        public void LevelSettings_BlobReferenceIsVisibleToReferenceScanner()
        {
            // ZTFS で書くので、参照索引(参照ビューア・削除時の参照置換)が中の Experience を拾う。
            byte[] blob = LevelSettingsExtension.Encode(new LevelSettings { Experience = ExperienceChoice.Use, DefaultExperience = Experience });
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
            extension.SetExperience(document, ExperienceChoice.Use, Experience);
            var source = new FakeSource { ProjectExperience = OtherExperience, ProjectDefaultRules = "Game.MyRules" };
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge, levelSettings: extension, gameSettings: source);

            sync.Attach(document);

            int settingsIndex = bridge.Sent.FindIndex(static m => m is GameSettingsMsg);
            Assert.True(settingsIndex >= 0);
            Assert.IsType<EndLoadLevel>(bridge.Sent[settingsIndex + 1]); // End の直前(End 時点で揃っている)
            var message = (GameSettingsMsg)bridge.Sent[settingsIndex];
            Assert.Equal(ExperienceChoice.Use, message.LevelChoice);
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

            extension.SetExperience(document, ExperienceChoice.Use, Experience);
            GameSettingsMsg level = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
            Assert.Equal(Experience, level.LevelExperience);

            bridge.Sent.Clear();
            extension.SetExperience(document, ExperienceChoice.None, AssetId.Empty);
            GameSettingsMsg none = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
            Assert.Equal(ExperienceChoice.None, none.LevelChoice);
            Assert.False(none.LevelExperience.IsValid);
            extension.SetExperience(document, ExperienceChoice.Use, Experience);

            bridge.Sent.Clear();
            source.ProjectDefaultRules = "Game.MyRules";
            source.Raise();
            GameSettingsMsg project = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
            Assert.Equal(Experience, project.LevelExperience); // 全状態の再送
            Assert.Equal("Game.MyRules", project.ProjectDefaultRules);

            // 同期していない別のドキュメントの変更は送らない。
            bridge.Sent.Clear();
            extension.SetExperience(NewLevel(extension), ExperienceChoice.Use, OtherExperience);
            Assert.Empty(bridge.Sent);
        }

        [Fact]
        public void EmptySnapshot_WhenNoLevelIsOpen_StillCarriesSettings()
        {
            // ランタイムは受信完了まで Play を待つので、レベルが無くても Begin + 起動構成 + End を送る。
            var source = new FakeSource { ProjectExperience = OtherExperience };
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge, levelSettings: new LevelSettingsExtension(), gameSettings: source);

            sync.SendEmptySnapshot();

            Assert.Collection(bridge.Sent,
                static m => Assert.IsType<BeginLoadLevel>(m),
                m =>
                {
                    GameSettingsMsg settings = Assert.IsType<GameSettingsMsg>(m);
                    Assert.Equal(ExperienceChoice.Inherit, settings.LevelChoice);
                    Assert.Equal(OtherExperience, settings.ProjectExperience);
                },
                static m => Assert.IsType<EndLoadLevel>(m));

            // 設定の変更はレベルが無くても送る(レベル設定 = 継承)。
            bridge.Sent.Clear();
            source.Raise();
            Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent));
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

        // ===== 衝突チャネル(Docs/Design/CollisionChannels.md) =====

        [Fact]
        public void CollisionSettings_DefaultsMatchEngineChannelsAndPackResponses()
        {
            var collision = new CollisionProjectSettings();
            Assert.Equal(8, collision.Channels.Count);
            Assert.Equal(0, collision.FindChannelBit("WorldStatic"));
            Assert.Equal(2, collision.FindChannelBit("Pawn"));
            Assert.Equal(3, collision.FindChannelBit("Visibility"));
            Assert.Null(collision.FindChannelBit("NoSuchChannel"));

            // 全 Block = 0xAAAA...、全 Ignore = 0、全 Overlap = 0x5555...。
            Assert.Equal(0xAAAAAAAAAAAAAAAAul, CollisionProjectSettings.Fill(CollisionResponse.Block));
            Assert.Equal(0ul, CollisionProjectSettings.Fill(CollisionResponse.Ignore));
            Assert.Equal(0x5555555555555555ul, CollisionProjectSettings.Fill(CollisionResponse.Overlap));

            // Pawn プリセット = 種別 Pawn(2)・Visibility(3)だけ Ignore・他は Block。
            IReadOnlyList<CollisionPresetInfo> presets = collision.ToPresetInfos();
            CollisionPresetInfo pawn = Assert.Single(presets, p => p.Name == "Pawn");
            Assert.Equal(2, pawn.ObjectChannel);
            Assert.Equal(CollisionResponse.Ignore, CollisionProjectSettings.GetResponse(pawn.Responses, 3));
            Assert.Equal(CollisionResponse.Block, CollisionProjectSettings.GetResponse(pawn.Responses, 0));
            Assert.Equal(CollisionResponse.Block, CollisionProjectSettings.GetResponse(pawn.Responses, 31));
            // Trigger = 既定 Overlap・Visibility Ignore。
            CollisionPresetInfo trigger = Assert.Single(presets, p => p.Name == "Trigger");
            Assert.Equal(CollisionResponse.Overlap, CollisionProjectSettings.GetResponse(trigger.Responses, 0));
            Assert.Equal(CollisionResponse.Ignore, CollisionProjectSettings.GetResponse(trigger.Responses, 3));
            // SetResponse は隣を壊さない。
            ulong packed = CollisionProjectSettings.SetResponse(pawn.Responses, 4, CollisionResponse.Overlap);
            Assert.Equal(CollisionResponse.Overlap, CollisionProjectSettings.GetResponse(packed, 4));
            Assert.Equal(CollisionResponse.Ignore, CollisionProjectSettings.GetResponse(packed, 3));
            Assert.Equal(CollisionResponse.Block, CollisionProjectSettings.GetResponse(packed, 5));
        }

        [Fact]
        public void CollisionSettings_RoundTripThroughProjectToml_WithCustomChannelAndPreset()
        {
            var config = new ConfigService(Path.Combine(_dir, "UserEditor.toml"), projectConfigDir: Path.Combine(_dir, "Config"));
            CollisionProjectSettings collision = config.Load<CollisionProjectSettings>();
            collision.Channels.Add(new CollisionChannelSetting { Name = "Projectile", Bit = 8, DefaultResponse = CollisionResponse.Overlap });
            collision.Presets.Add(new CollisionPresetSetting { Name = "Bullet", ObjectType = "Projectile", DefaultResponse = CollisionResponse.Ignore }
                .With("WorldStatic", CollisionResponse.Block).With("Pawn", CollisionResponse.Overlap));
            config.Save(collision);
            Assert.True(File.Exists(Path.Combine(_dir, "Config", "Collision.toml"))); // PerProject = Config/<FileName>.toml

            CollisionProjectSettings reloaded = new ConfigService(Path.Combine(_dir, "UserEditor.toml"), projectConfigDir: Path.Combine(_dir, "Config"))
                .Load<CollisionProjectSettings>();
            Assert.Equal(9, reloaded.Channels.Count);
            Assert.Equal(8, reloaded.FindChannelBit("Projectile"));
            Assert.Equal(CollisionResponse.Overlap, reloaded.Channels[8].DefaultResponse);
            CollisionPresetInfo bullet = Assert.Single(reloaded.ToPresetInfos(), p => p.Name == "Bullet");
            Assert.Equal(8, bullet.ObjectChannel);
            Assert.Equal(CollisionResponse.Block, CollisionProjectSettings.GetResponse(bullet.Responses, 0));
            Assert.Equal(CollisionResponse.Overlap, CollisionProjectSettings.GetResponse(bullet.Responses, 2));
            Assert.Equal(CollisionResponse.Ignore, CollisionProjectSettings.GetResponse(bullet.Responses, 1));
            // 既定のプリセットも残っている(リスト全体が書かれる)。
            Assert.Contains(reloaded.Presets, p => p.Name == "Pawn");
        }

        [Fact]
        public void ProjectSettingsCook_WritesCollisionChannelsAndPresets()
        {
            var collision = new CollisionProjectSettings();
            byte[] bytes = ProjectSettingsCook.Build(new GameProjectSettings(), collision, out _);
            byte[] withoutCollision = ProjectSettingsCook.Build(new GameProjectSettings(), null, out _);
            Assert.True(bytes.Length > withoutCollision.Length); // 表が tail に載る
            // 名前は UTF-8 でそのまま blob に入る。
            string text = System.Text.Encoding.UTF8.GetString(bytes);
            Assert.Contains("WorldStatic", text);
            Assert.Contains("Visibility", text);
            Assert.Contains("PhysicsActor", text);
        }

        [Fact]
        public void Snapshot_GameSettingsCarriesCollisionChannelsAndPresets()
        {
            var collision = new CollisionProjectSettings();
            var source = new FakeSource
            {
                CollisionChannels = collision.ToChannelInfos(),
                CollisionPresets = collision.ToPresetInfos(),
            };
            var bridge = new FakeBridge();
            using var sync = new SceneSyncService(bridge, gameSettings: source);
            sync.SendEmptySnapshot();

            GameSettingsMsg message = Assert.IsType<GameSettingsMsg>(Assert.Single(bridge.Sent, static m => m is GameSettingsMsg));
            Assert.Equal(8, message.CollisionChannels.Count);
            Assert.Equal("Pawn", message.CollisionChannels[2].Name);
            Assert.Contains(message.CollisionPresets, p => p.Name == "BlockAll" && p.Responses == 0xAAAAAAAAAAAAAAAAul);
            Assert.Contains(message.CollisionPresets, p => p.Name == "NoCollision" && p.Responses == 0ul);
        }

        [Fact]
        public void GameSettingsSource_ReloadsCollisionOnSave()
        {
            var config = new ConfigService(Path.Combine(_dir, "UserEditor.toml"), projectConfigDir: Path.Combine(_dir, "Config"));
            using var source = new GameSettingsSource(config);
            Assert.Equal(8, source.CollisionChannels.Count); // 既定
            int changed = 0;
            source.Changed += () => changed++;

            var collision = new CollisionProjectSettings();
            collision.Channels.Add(new CollisionChannelSetting { Name = "Projectile", Bit = 8 });
            config.Save(collision);

            Assert.Equal(1, changed);
            Assert.Equal(9, source.CollisionChannels.Count);
            Assert.Contains(source.CollisionChannels, c => c.Name == "Projectile" && c.Bit == 8);
        }
    }
}
