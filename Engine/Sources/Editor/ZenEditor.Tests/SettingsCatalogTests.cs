using System.Linq;
using Xunit;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 「保存([SettingsFile])」と「表示(ISettingsUIProvider)」の関心分離を検証する。
    /// 保存対象でも ISettingsUIProvider を実装しなければ Preferences には出ない。
    /// </summary>
    public class SettingsCatalogTests
    {
        // 保存はされるが UI には出さない設定。
        [SettingsFile(SettingsFileType.PerProject)]
        public sealed class SavedButHidden
        {
            public int X { get; set; }
        }

        // 保存もされ、Preferences にも出る設定。
        [SettingsFile(SettingsFileType.Editor)]
        public sealed class ShownPage : ISettingsUIProvider
        {
            public string SettingsTitle => "Test Page";
            public int Y { get; set; }
        }

        [Fact]
        public void IsUIVisible_GatesOnInterfaceNotAttribute()
        {
            Assert.True(SettingsCatalog.IsUIVisible(typeof(ShownPage)));
            Assert.False(SettingsCatalog.IsUIVisible(typeof(SavedButHidden)));
        }

        [Fact]
        public void Discover_ReturnsOnlyUIProviders()
        {
            var found = SettingsCatalog.Discover(typeof(SettingsCatalogTests).Assembly);

            Assert.Contains(typeof(ShownPage), found);
            Assert.DoesNotContain(typeof(SavedButHidden), found);
        }

        // プロジェクト単位で UI に出る設定(= ゲーム設定の置き場)。
        [SettingsFile(SettingsFileType.PerProject)]
        public sealed class ProjectPage : ISettingsUIProvider
        {
            public string SettingsTitle => "Project Page";
            public int Z { get; set; }
        }

        /// <summary>
        /// 置き場の振り分けは保存先の種類で決まる: プロジェクト単位 = ゲーム設定、個人・エディタ単位 = エディタ設定。
        /// 実際のページも確かめる(ゲームの設定がエディタ設定に紛れ込まない・逆も)。
        /// </summary>
        [Fact]
        public void Scope_SplitsEditorPreferencesAndProjectSettings_BySaveLocation()
        {
            Assert.Equal(SettingsScope.Editor, SettingsCatalog.ScopeOf(typeof(ShownPage)));
            Assert.Equal(SettingsScope.Project, SettingsCatalog.ScopeOf(typeof(ProjectPage)));
            var editorPages = SettingsCatalog.Discover(SettingsScope.Editor, typeof(SettingsCatalogTests).Assembly);
            var gamePages = SettingsCatalog.Discover(SettingsScope.Project, typeof(SettingsCatalogTests).Assembly);
            Assert.Contains(typeof(ShownPage), editorPages);
            Assert.DoesNotContain(typeof(ProjectPage), editorPages);
            Assert.Contains(typeof(ProjectPage), gamePages);
            Assert.DoesNotContain(typeof(ShownPage), gamePages);

            System.Reflection.Assembly[] real =
            {
                typeof(ZenEditor.App.Config.EditorGeneralConfig).Assembly,
                typeof(ZenEditor.ScriptData.GameProjectSettings).Assembly,
            };
            var realEditor = SettingsCatalog.Discover(SettingsScope.Editor, real);
            var realGame = SettingsCatalog.Discover(SettingsScope.Project, real);
            Assert.Contains(typeof(ZenEditor.App.Config.EditorGeneralConfig), realEditor);
            Assert.Contains(typeof(ZenEditor.App.Config.RuntimeSettings), realEditor); // 埋め込みランタイムの起動 = エディタ側の設定
            Assert.DoesNotContain(typeof(ZenEditor.ScriptData.GameProjectSettings), realEditor);
            Assert.Contains(typeof(ZenEditor.ScriptData.GameProjectSettings), realGame);
            Assert.DoesNotContain(typeof(ZenEditor.App.Config.EditorGeneralConfig), realGame);
        }

        [Fact]
        public void SettingsFileTypeOf_ReadsAttribute_DefaultsPerUser()
        {
            Assert.Equal(SettingsFileType.Editor, ConfigService.SettingsFileTypeOf(typeof(ShownPage)));
            Assert.Equal(SettingsFileType.PerProject, ConfigService.SettingsFileTypeOf(typeof(SavedButHidden)));
            Assert.Equal(SettingsFileType.PerUser, ConfigService.SettingsFileTypeOf(typeof(SettingsCatalogTests)));
        }
    }
}
