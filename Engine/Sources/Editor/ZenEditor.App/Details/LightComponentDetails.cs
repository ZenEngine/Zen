using Avalonia.Controls;
using Avalonia.Layout;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Reflection;

namespace ZenEditor.App.Details
{
    /// <summary>
    /// LightComponent(と全派生: Point/Spot/Directional)の詳細パネル customization。
    /// IDetailCustomization 基盤の dogfood を兼ねる:
    ///  - カテゴリの改名/先頭固定(既定カテゴリ "General" → "Light")
    ///  - GetProperty 経由のカスタム行(強度プリセット)= 複数選択で全対象へ適用・対象別 Undo
    /// 継承チェーン解決により PointLight + DirectionalLight の複数選択でもこれが 1 回だけ走る。
    /// </summary>
    internal sealed class LightComponentDetails : IDetailCustomization
    {
        public void CustomizeDetails(IDetailLayoutBuilder builder)
        {
            // C++ 側は field へ category 未指定 = 全部 "General" に落ちる。ライトらしい名前へ。
            builder.EditCategory("General", displayName: "Light", sortOrder: 0);

            // 強度プリセット。ハンドルは行と同一インスタンス(builder.GetProperty)なので、
            // 複数選択でも全対象へ適用され、Undo は対象別の値へ復元される。
            PropertyHandle? intensity = builder.GetProperty("_intensity");
            if (intensity == null)
            {
                return; // スキーマに強度が無い(将来のリネーム等)なら黙って出さない
            }

            var presets = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 4,
            };
            foreach (double value in new[] { 1.0, 5.0, 20.0 })
            {
                var button = new Button { Content = value.ToString("0"), Padding = new Avalonia.Thickness(8, 2) };
                double captured = value;
                button.Click += (_, _) =>
                {
                    intensity.SetDouble(captured);
                    // エディタ Control は値変更を購読しない(書き方向のみ)ため、外から書いたら
                    // リビルド要求で表示を追従させる(組み込み Reset と同じ契約)。
                    builder.RequestRebuild();
                };
                presets.Children.Add(button);
            }

            builder.EditCategory("General")
                .AddCustomRow("IntensityPresets")
                .NameText("Intensity Presets")
                .FilterString("intensity presets")
                .ValueContent(presets);
        }
    }

    /// <summary>
    /// LightComponent への登録宣言。RegisterServices 時に DI へ入る(= パネル VM の初回ビルドに間に合う。
    /// IModuleContribution だと実行が VM 解決より後で初回描画に反映されない)。
    /// </summary>
    internal sealed class LightComponentDetailsRegistration : IDetailCustomizationRegistration
    {
        public TypeId ClassId => "LightComponent";

        public IDetailCustomization Create() => new LightComponentDetails();
    }
}
