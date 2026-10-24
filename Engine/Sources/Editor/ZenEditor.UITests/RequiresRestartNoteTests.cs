using System.Linq;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>
    /// [RequiresRestart] を付けた設定は、名前列の**ツールチップ**で再起動が要ることを伝える
    /// (行にバッジは出さない: 設定画面は行が密で、名前列が詰まって読みにくくなるため)。
    /// 値の編集は普通にできる —— 反映が次回起動になるだけで、読み取り専用ではない。
    /// </summary>
    public class RequiresRestartNoteTests
    {
        private sealed class Settings
        {
            [RequiresRestart(RestartScope.Runtime)]
            public string Arguments { get; set; } = string.Empty;

            [RequiresRestart(RestartScope.RuntimeAndEditor)]
            public bool Experimental { get; set; }

            public double FieldOfView { get; set; } = 90.0;
        }

        [AvaloniaFact]
        public void RowToolTipsCarryTheRestartNote()
        {
            var config = new Settings();
            ConfigSchema schema = ConfigReflector.BuildSchema(config.GetType());
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(schema.Root, new NativeTarget(config));

            DetailRow arguments = vm.Rows.First(r => r.Header == "Arguments");
            Assert.Contains("ランタイム", arguments.RestartToolTip);
            Assert.StartsWith("Arguments", arguments.HeaderToolTip); // 表示名 + 説明(名前が消えない)
            Assert.Contains("ランタイム", arguments.HeaderToolTip);
            Assert.NotNull(arguments.Editor); // 編集はできる(反映が次回起動になるだけ)

            DetailRow experimental = vm.Rows.First(r => r.Header == "Experimental");
            Assert.Contains("エディタごと", experimental.RestartToolTip); // 範囲が違えば案内も違う

            // 付けていない行は表示名だけ(よけいな注記を足さない)。
            DetailRow immediate = vm.Rows.First(r => r.Header == "FieldOfView");
            Assert.Equal(string.Empty, immediate.RestartToolTip);
            Assert.Equal("FieldOfView", immediate.HeaderToolTip);
        }
    }
}
