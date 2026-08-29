using System.ComponentModel;
using ZenEditor.Reflection.Config;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Settings;

namespace ZenEditor.App.Config
{
    /// <summary>
    /// 埋め込みランタイム(<c>Zen-Entry.exe</c>)の起動設定(ユーザー単位)。
    /// Debug / Release それぞれに exe パスを**明示指定**できる。空(既定)なら「エディタと同じ構成」の
    /// dev レイアウト(<c>binaries/win64/&lt;config&gt;/Zen-Entry.exe</c>)を使う(解決は <c>RuntimeLocator</c>)。
    /// 明示指定があればそちらを優先する。保存は <see cref="SettingsFileAttribute"/>(PerUser)、
    /// Preferences 表示は <see cref="ISettingsUIProvider"/>。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed partial class RuntimeSettings : ObservableObject, ISettingsUIProvider
    {
        public RuntimeSettings()
        {
            DebugRuntimeExe = string.Empty;
            ReleaseRuntimeExe = string.Empty;
            RuntimeArguments = string.Empty;
        }

        public string SettingsTitle => "Runtime";

        public int SettingsOrder => 10;

        [ObservableProperty]
        [DisplayName("Debug runtime exe")]
        [Category("Runtime")]
        [Description("Debug ビルドのエディタが起動するランタイム exe。空なら binaries/win64/debug/Zen-Entry.exe。")]
        [FilePath(Extensions = "exe", Title = "Debug ランタイム exe を選択")]
        public partial string DebugRuntimeExe { get; set; }

        [ObservableProperty]
        [DisplayName("Release runtime exe")]
        [Category("Runtime")]
        [Description("Release ビルドのエディタが起動するランタイム exe。空なら binaries/win64/retail/Zen-Entry.exe。")]
        [FilePath(Extensions = "exe", Title = "Release ランタイム exe を選択")]
        public partial string ReleaseRuntimeExe { get; set; }

        [ObservableProperty]
        [DisplayName("Runtime arguments")]
        [Category("Runtime")]
        [Description("ランタイムの起動引数(例: --attachPIX)。exe パスではなく引数のみを書く。次回のランタイム起動から有効")]
        public partial string RuntimeArguments { get; set; }
    }
}
