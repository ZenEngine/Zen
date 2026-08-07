using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.Mathematics;

namespace ZenEditor.UITests
{
    /// <summary>
    /// ColorPicker(コントロール)の連動テスト。状態は StyledProperty でコントロール自身が持つ
    /// (VM なし・DataContext 不使用)ので、プロパティ編集 → 派生値の同期をそのまま検証する。
    /// </summary>
    public sealed class ColorPickerTests
    {
        [AvaloniaFact]
        public void EditLinearR_UpdatesHexAndColor()
        {
            var picker = new ColorPicker(); // 既定は白(線形 1,1,1,1)
            picker.R = 0f;

            Assert.Equal(0f, picker.Color.R);
            Assert.Equal("#00FFFF", picker.Hex); // sRGB(0,1,1)
        }

        [AvaloniaFact]
        public void SetHex_UpdatesLinearRgba()
        {
            var picker = new ColorPicker();
            picker.Hex = "#000000";

            Assert.Equal(0f, picker.Color.R, 4);
            Assert.Equal(0f, picker.Color.G, 4);
            Assert.Equal(0f, picker.Color.B, 4);
        }

        [AvaloniaFact]
        public void EditHsvHue_KeepsHue_NoJumpAtZeroSat()
        {
            var picker = new ColorPicker();
            picker.Sat = 0.0; // 彩度0
            picker.Hue = 200; // 色相を設定

            // 彩度0でも色相は保持される(飛ばない)。
            Assert.Equal(200, picker.Hue, 1);
        }

        [AvaloniaFact]
        public void SetColor_FromOutside_UpdatesDerived()
        {
            var picker = new ColorPicker();
            picker.Color = new LinearColor(1f, 0f, 0f, 1f);

            Assert.Equal(1f, picker.R);
            Assert.Equal(0f, picker.G);
            Assert.Equal("#FF0000", picker.Hex);
            Assert.Equal(0, picker.Hue, 1); // 赤 = 色相0
        }
    }
}
