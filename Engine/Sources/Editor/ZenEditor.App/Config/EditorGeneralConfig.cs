using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.Config
{
    public enum GizmoSpace { World, Local }

    /// <summary>ギズモ操作モード。値はランタイム GizmoMode / GizmoStateMsg の mode バイトと一致。</summary>
    public enum GizmoMode { Translate, Rotate, Scale, Select }

    /// <summary>
    /// エディタの一般設定。public 読み書きプロパティが TOML(ユーザー層)へスパース保存され、
    /// PropertyGrid(Details)で編集できる。observable なので変更を即座に反映(live-apply)できる。
    /// 保存は [SettingsFile]、Preferences 表示は <see cref="ISettingsUIProvider"/>、表示メタは C# 標準属性。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed partial class EditorGeneralConfig : ObservableObject, ISettingsUIProvider
    {
        public EditorGeneralConfig()
        {
            FieldOfView = 90.0;
            ShowGrid = true;
            ShowEditorIcons = true;
            CameraSpeed = 4;
            ConfirmOnExit = true;
            AutoSaveMinutes = 10;
            Author = string.Empty;
        }

        public string SettingsTitle => "General";

        [ObservableProperty]
        [DisplayName("Field of View")]
        [Category("Viewport")]
        [Min(10)]
        [Max(170)]
        [Description("ビューポートの視野角(度)")]
        public partial double FieldOfView { get; set; }

        [ObservableProperty]
        [DisplayName("Show Grid")]
        [Category("Viewport")]
        [Description("ビューポートの床グリッド表示。Viewport → Show Grid(またはツールバー)の切替がここへ保存される")]
        public partial bool ShowGrid { get; set; }

        [ObservableProperty]
        [DisplayName("Show Editor Icons")]
        [Category("Viewport")]
        [Description("ビューポートの開発アイコン(ライト/プローブ等のビルボード)表示。ツールバー「表示 ▾」の切替がここへ保存される")]
        public partial bool ShowEditorIcons { get; set; }

        [ObservableProperty]
        [DisplayName("Camera Speed")]
        [Category("Viewport")]
        [Min(1)]
        [Max(8)]
        [Description("エディタカメラのフライ(WASD)速度段階 1..8(camera.speed。4 = 4 m/s、1 段で 2 倍)。ツールバーのスライダ / ビューポート内 RMB+ホイールの変更がここへ保存される")]
        public partial int CameraSpeed { get; set; }

        [ObservableProperty]
        [Category("Viewport")]
        public partial GizmoSpace GizmoSpace { get; set; }

        [ObservableProperty]
        [Category("Viewport")]
        [Description("ギズモ操作モード(選択/移動/回転/スケール)。ツールバー/ビューポート Q/W/E/R の切替がここへ保存される")]
        public partial GizmoMode GizmoMode { get; set; }

        [ObservableProperty]
        [DisplayName("Viewport Split (2x2)")]
        [Category("Viewport")]
        [Description("メインビューポートの 4 分割(2x2)。ツールバーの切替がここへ保存される")]
        public partial bool ViewportSplit { get; set; }


        [ObservableProperty]
        [Category("General")]
        public partial bool ConfirmOnExit { get; set; }

        [ObservableProperty]
        [DisplayName("Auto-save (minutes)")]
        [Category("General")]
        [Min(0)]
        [Max(120)]
        public partial int AutoSaveMinutes { get; set; }

        [ObservableProperty]
        [Category("General")]
        public partial string Author { get; set; }
    }
}
