using System.Collections.Generic;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.Config
{
    public enum GizmoSpace { World, Local }

    /// <summary>
    /// エディタの一般設定。[Config] の付いたプロパティが TOML(UserEditor.toml)へスパース保存され、
    /// PropertyGrid(Details)で編集できる。将来は Engine/Project/User の各 *.toml で層上書きする。
    /// </summary>
    [ConfigSection("Editor.General")]
    public sealed class EditorGeneralConfig
    {
        [Config(Category = "Viewport", DisplayName = "Field of View", Min = 10, Max = 170,
            Tooltip = "ビューポートの視野角(度)")]
        public double FieldOfView { get; set; } = 90.0;

        [Config(Category = "Viewport")]
        public bool ShowGrid { get; set; } = true;

        [Config(Category = "Viewport")]
        public GizmoSpace GizmoSpace { get; set; } = GizmoSpace.World;

        [Config(Category = "General")]
        public bool ConfirmOnExit { get; set; } = true;

        [Config(Category = "General", Min = 0, Max = 120, DisplayName = "Auto-save (minutes)")]
        public int AutoSaveMinutes { get; set; } = 10;

        [Config(Category = "General")]
        public string Author { get; set; } = string.Empty;
    }
}
