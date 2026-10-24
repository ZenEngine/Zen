using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using Xunit;
using ZenEditor.Reflection.Config;
using ZenEditor.ScriptData;
using ZenEditor.ScriptData.Cook;
using ZenEditor.Settings;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 設定の置き場の 2 本の軸(Docs/Design/EditorSettings.md): 共有の範囲(<see cref="SettingsFileType"/>)と使い道(<see cref="SettingsUsage"/>)。
    /// </summary>
    public sealed class SettingsUsageRulesTests
    {
        /// <summary>エディタの全アセンブリ(ZenEditor.*)を読み込んだうえで、設定クラスを集める。</summary>
        private static IReadOnlyList<Type> AllSettingsTypes()
        {
            // 参照だけでは読み込まれていないアセンブリもあるので、テスト exe の隣の ZenEditor.*.dll を全部読む。
            // 読めないアセンブリ・型があれば**失敗にする**(その中の設定を検査しないまま通さない)。
            var failures = new List<string>();
            foreach (string dll in Directory.EnumerateFiles(AppContext.BaseDirectory, "ZenEditor.*.dll"))
            {
                string name = Path.GetFileNameWithoutExtension(dll);
                if (name.Contains("Tests", StringComparison.Ordinal))
                {
                    continue;
                }
                try
                {
                    Assembly.Load(new AssemblyName(name));
                }
                catch (Exception e)
                {
                    failures.Add($"{name}: {e.GetType().Name}: {e.Message}");
                }
            }
            var types = new List<Type>();
            foreach (Assembly assembly in AppDomain.CurrentDomain.GetAssemblies()
                         .Where(a => a.GetName().Name is { } n && n.StartsWith("ZenEditor.", StringComparison.Ordinal) && !n.Contains("Tests")))
            {
                Type[] all;
                try
                {
                    all = assembly.GetTypes();
                }
                catch (ReflectionTypeLoadException e)
                {
                    failures.Add($"{assembly.GetName().Name}: " + string.Join(" / ", e.LoaderExceptions.Select(x => x?.Message)));
                    all = e.Types.Where(t => t != null).ToArray()!;
                }
                types.AddRange(all.Where(t => t is { IsClass: true, IsAbstract: false }
                    && (Attribute.IsDefined(t, typeof(SettingsFileAttribute)) || typeof(ISettingsUIProvider).IsAssignableFrom(t)
                        || Attribute.IsDefined(t, typeof(SettingsUsageAttribute)))));
            }
            Assert.True(failures.Count == 0, "設定を探すアセンブリ / 型を読めない:\n" + string.Join("\n", failures));
            return types;
        }

        [Fact]
        public void EverySettingsClass_FollowsTheRules()
        {
            IReadOnlyList<Type> types = AllSettingsTypes();
            // 探す範囲が空振りしていないこと(個人・共有・cook・ゲームの代表)。
            Assert.Contains(typeof(ZenEditor.App.Config.EditorGeneralConfig), types);
            Assert.Contains(typeof(GameProjectSettings), types);
            Assert.Contains(typeof(ZenEditor.Terrain.TerrainAttributeSettings), types);

            List<string> violations = types.Select(SettingsCatalog.RuleViolationOf).OfType<string>().ToList();
            Assert.True(violations.Count == 0, string.Join("\n", violations));
        }

        [Fact]
        public void GameSettings_AreExactlyWhatTheProjectSettingsCookBakes()
        {
            HashSet<Type> game = AllSettingsTypes().Where(t => SettingsCatalog.UsageOf(t) == SettingsUsage.Game).ToHashSet();
            Assert.Equal(ProjectSettingsCook.BakedTypes.ToHashSet(), game);
            Assert.Equal(SettingsUsage.Cook, SettingsCatalog.UsageOf(typeof(ZenEditor.Terrain.TerrainAttributeSettings)));
        }

        // ---- 規則の検査関数そのもの(負例)----

        public sealed class UndeclaredShared { }

        [SettingsFile(SettingsFileType.PerProject)]
        public sealed class SharedWithoutUsage { }

        [SettingsUsage(SettingsUsage.Game)]
        public sealed class PersonalGameWithoutFileAttribute { } // 属性なし = PerUser

        [SettingsFile(SettingsFileType.Editor)]
        [SettingsUsage(SettingsUsage.Cook)]
        public sealed class EditorScopedCook { }

        [SettingsFile(SettingsFileType.PerProject)]
        [SettingsUsage(SettingsUsage.Cook)]
        public sealed class SharedCook { }

        [Fact]
        public void RuleViolation_CatchesMissingOrForbiddenUsage()
        {
            Assert.Null(SettingsCatalog.RuleViolationOf(typeof(UndeclaredShared))); // 個人・省略 = Authoring
            Assert.NotNull(SettingsCatalog.RuleViolationOf(typeof(SharedWithoutUsage)));
            Assert.NotNull(SettingsCatalog.RuleViolationOf(typeof(PersonalGameWithoutFileAttribute)));
            Assert.NotNull(SettingsCatalog.RuleViolationOf(typeof(EditorScopedCook)));
            Assert.Null(SettingsCatalog.RuleViolationOf(typeof(SharedCook)));
        }

        // ---- 焼く経路 = WriteFromConfig(CLI もこれを呼ぶ)----

        [Fact]
        public void WriteFromConfig_BakesTheSavedGameAndCollisionSettings()
        {
            string dir = Path.Combine(Path.GetTempPath(), "zen-projsettings-" + Guid.NewGuid().ToString("N"));
            try
            {
                var config = new ConfigService(Path.Combine(dir, "User.toml"), projectConfigDir: Path.Combine(dir, "Config"));
                var game = new GameProjectSettings { DefaultGameRules = "ZenTestRules_Baked" };
                config.Save(game);
                var collision = new CollisionProjectSettings();
                collision.Channels[collision.Channels.Count - 1].Name = "ZenTestChannel_Baked";
                config.Save(collision);

                (string path, _, _) = ProjectSettingsCook.WriteFromConfig(config, Path.Combine(dir, "Cooked"));
                string text = System.Text.Encoding.UTF8.GetString(File.ReadAllBytes(path));
                Assert.Contains("ZenTestRules_Baked", text);    // Game.toml の値
                Assert.Contains("ZenTestChannel_Baked", text);  // Collision.toml の値
            }
            finally
            {
                if (Directory.Exists(dir))
                {
                    Directory.Delete(dir, recursive: true);
                }
            }
        }

        // ---- 読み取りの層: 共有の設定は既定層を読まない ----

        [SettingsFile(SettingsFileType.PerProject, FileName = "LayerTest")]
        [SettingsUsage(SettingsUsage.Cook)]
        public sealed class SharedLayerProbe
        {
            public int Value { get; set; } = 1;
        }

        public sealed class PersonalLayerProbe
        {
            public int Value { get; set; } = 1;
        }

        [Fact]
        public void SharedSettings_IgnoreTheBaseLayers_PersonalOnesUseThem()
        {
            string dir = Path.Combine(Path.GetTempPath(), "zen-layers-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string baseLayer = Path.Combine(dir, "ProjectEditor.toml");
                File.WriteAllText(baseLayer, "[SharedLayerProbe]\nValue = 5\n\n[PersonalLayerProbe]\nValue = 7\n");
                var config = new ConfigService(Path.Combine(dir, "User.toml"), new[] { baseLayer }, projectConfigDir: Path.Combine(dir, "Config"));
                Assert.Equal(1, config.Load<SharedLayerProbe>().Value);   // 既定層の 5 は効かない(cook と同じ値)
                Assert.Equal(7, config.Load<PersonalLayerProbe>().Value); // 個人の設定は既定層が効く
            }
            finally
            {
                Directory.Delete(dir, recursive: true);
            }
        }
    }
}
