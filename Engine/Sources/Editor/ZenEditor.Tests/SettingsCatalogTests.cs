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

        [Fact]
        public void SettingsFileTypeOf_ReadsAttribute_DefaultsPerUser()
        {
            Assert.Equal(SettingsFileType.Editor, ConfigService.SettingsFileTypeOf(typeof(ShownPage)));
            Assert.Equal(SettingsFileType.PerProject, ConfigService.SettingsFileTypeOf(typeof(SavedButHidden)));
            Assert.Equal(SettingsFileType.PerUser, ConfigService.SettingsFileTypeOf(typeof(SettingsCatalogTests)));
        }
    }
}
