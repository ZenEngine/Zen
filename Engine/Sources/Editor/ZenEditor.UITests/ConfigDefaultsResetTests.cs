using System.Linq;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>設定の DetailPanel: コンストラクタの初期値のままなら Reset(変更マーク)は出ず、変えると出て、Reset で初期値へ戻る。</summary>
    public class ConfigDefaultsResetTests
    {
        private sealed class General
        {
            public General() => FieldOfView = 90.0;
            public double FieldOfView { get; set; }
        }

        [AvaloniaFact]
        public void ResetAppearsOnlyWhenValueDiffersFromConstructorDefault()
        {
            var config = new General();
            ConfigSchema schema = ConfigReflector.BuildSchema(config.GetType());
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(schema.Root, new NativeTarget(config));
            DetailRow row = vm.Rows.First(r => r.Header == "FieldOfView");
            Assert.False(row.IsModified);          // 90 = コンストラクタ既定 → Reset なし

            config.FieldOfView = 60.0;
            vm.RefreshValues();
            Assert.True(row.IsModified);           // 変えたら出る

            row.ResetAction!.Invoke();
            Assert.Equal(90.0, config.FieldOfView); // 既定へ戻る(0 ではない)
            Assert.False(row.IsModified);
        }
    }
}
