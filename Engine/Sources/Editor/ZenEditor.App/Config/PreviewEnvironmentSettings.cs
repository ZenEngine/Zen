using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.Config
{
    /// <summary>
    /// アセットプレビュー(メッシュ/マテリアル/プレハブ窓)の HDR 環境設定(ユーザー単位)。
    /// 専用アセットは作らない(ユーザー決定): HDRI は既存の TextureCube アセット(<see cref="CubeAsset"/>。
    /// AssetId&lt;T&gt; は AssetIdTypeAdapter 経由で TOML に Guid 保存され、Preferences ではアセットピッカーになる。
    /// 未設定 = エンジン同梱の既定環境)を参照し、向き/強度/背景表示/ぼかしは表示設定としてここに永続化する。
    /// 各プレビュー窓は Open 後にこの値をランタイムへ送り(preview.envrot / envintensity / envbg / envblur)、
    /// ツールバーの「環境 ▾」からの変更は即時反映+ここへ保存される(次に開く窓も同じ条件になる)。
    /// 保存は [SettingsFile](PerUser)、Preferences 表示は <see cref="ISettingsUIProvider"/>。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed partial class PreviewEnvironmentSettings : ObservableObject, ISettingsUIProvider
    {
        public PreviewEnvironmentSettings()
        {
            RotationDegrees = 0.0;
            Intensity = 1.0;
            ShowBackground = true;
            BackgroundBlur = 0.0;
        }

        public string SettingsTitle => "Preview Environment";

        public int SettingsOrder => 20;

        [ObservableProperty]
        [DisplayName("Environment cubemap")]
        [Category("Environment")]
        [Description("環境(HDRI)に使う TextureCube アセット。未設定ならエンジン同梱の既定環境(またはプロジェクト最初の TextureCube)")]
        public partial SoftAssetId<TextureCubeAsset> CubeAsset { get; set; }

        [ObservableProperty]
        [DisplayName("Rotation (degrees)")]
        [Category("Environment")]
        [Min(0)]
        [Max(360)]
        [Description("環境の向き(Y 軸回転・度)。IBL(反射/拡散)と背景の両方に効く")]
        public partial double RotationDegrees { get; set; }

        [ObservableProperty]
        [DisplayName("Intensity")]
        [Category("Environment")]
        [Min(0)]
        [Max(8)]
        [Description("環境の強度(輝度スケール。1 = 等倍)。IBL と背景の両方に効く")]
        public partial double Intensity { get; set; }

        [ObservableProperty]
        [DisplayName("Show background")]
        [Category("Environment")]
        [Description("環境を背景に描く。OFF = 環境は IBL にだけ使い、背景は無地のチェッカーボード(シルエット確認向き)")]
        public partial bool ShowBackground { get; set; }

        [ObservableProperty]
        [DisplayName("Background blur")]
        [Category("Environment")]
        [Min(0)]
        [Max(8)]
        [Description("背景のぼかし(サンプルする mip 段。0 = 鮮明)。IBL には影響しない")]
        public partial double BackgroundBlur { get; set; }
    }
}
