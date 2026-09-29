using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Terrain;

namespace ZenEditor.App.Details
{
    /// <summary>
    /// Terrain パネルの「ブラシ設定」の出し分け(ProceduralLandscape.md §8.2 (g))。「開始地点の高さに均す」は均すのときだけ、
    /// 目標高さは均す かつ 開始地点を使わないときだけ出す。
    /// 表示条件の属性は使わず、パネル専用の customization で決める(ブラシの種類はパネル外の状態 = 種類が変わったら
    /// パネル側が Refresh してここを走らせ直す)。
    /// </summary>
    /// <summary>ブラシ設定の出し分けに要る「道具の状態」(パネル外の状態 = 変わったらパネルが Refresh する)。</summary>
    internal readonly record struct TerrainBrushToolContext(bool IsFlatten, bool IsRaiseOrLower, bool IsPaint);

    internal sealed class TerrainBrushDetailsRegistration(System.Func<TerrainBrushToolContext> context, TerrainBrushSettings settings) : IDetailCustomizationRegistration
    {
        public TypeId ClassId => ConfigReflector.TypeIdOf(typeof(TerrainBrushSettings));

        public IDetailCustomization Create() => new Customization(context, settings);

        private sealed class Customization(System.Func<TerrainBrushToolContext> context, TerrainBrushSettings settings) : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                TerrainBrushToolContext tool = context();
                if (!tool.IsFlatten)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.FlattenFromStart));
                    builder.HideProperty(nameof(TerrainBrushSettings.TargetHeight));
                }
                else if (settings.FlattenFromStart)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.TargetHeight));
                }
                // §13.13 選択肢の出し分け: 蓄積上限 = 盛る/削るだけ、塗りの上限・塗る値 = 塗るだけ、マスク = 形が Alpha/Pattern だけ。
                if (!tool.IsRaiseOrLower)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.Buildup));
                }
                if (!tool.IsPaint)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.PaintBuildup));
                    builder.HideProperty(nameof(TerrainBrushSettings.PaintValue));
                }
                if (settings.Shape == TerrainBrushShape.Circle)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.MaskPath));
                    builder.HideProperty(nameof(TerrainBrushSettings.MaskRotation));
                }
                if (settings.Shape != TerrainBrushShape.Pattern)
                {
                    builder.HideProperty(nameof(TerrainBrushSettings.PatternScale));
                }
            }
        }
    }

    /// <summary>Terrain パネル「生成・ベイク」の侵食パラメータ: 細かい係数(「侵食(詳細)」)は既定で閉じる。</summary>
    internal sealed class TerrainErosionDetailsRegistration : IDetailCustomizationRegistration
    {
        public TypeId ClassId => ConfigReflector.TypeIdOf(typeof(TerrainErosionSettings));

        public IDetailCustomization Create() => new Customization();

        private sealed class Customization : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                builder.EditCategory(TerrainErosionSettings.CategoryName, sortOrder: 0);
                builder.EditCategory(TerrainErosionSettings.AdvancedCategoryName, sortOrder: 1).InitiallyExpanded = false;
            }
        }
    }

    /// <summary>
    /// Terrain パネルの「選択中のレイヤー」の出し分け。見出しにレイヤー名を出し、生成物(Splines/Patches)は高さの
    /// 数値を持たないので不透明度などを隠して案内を出す。「詳細」カテゴリは既定で閉じる。
    /// </summary>
    internal sealed class TerrainLayerDetailsRegistration : IDetailCustomizationRegistration
    {
        public TypeId ClassId => ConfigReflector.TypeIdOf(typeof(TerrainLayerProperties));

        public IDetailCustomization Create() => new Customization();

        private sealed class Customization : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                if (builder.SelectedTargets.Count != 1
                    || (builder.SelectedTargets[0] as NativeTarget)?.Instance is not TerrainLayerProperties props)
                {
                    return;
                }
                TerrainEditLayer layer = props.Layer;
                string name = string.IsNullOrEmpty(layer.Name) ? "(無名のレイヤー)" : layer.Name;
                builder.EditCategory(TerrainLayerProperties.CategoryName, $"選択中のレイヤー: {name}", sortOrder: 0);
                builder.EditCategory(TerrainLayerProperties.AdvancedCategoryName, sortOrder: 1).InitiallyExpanded = false;
                // 名前・表示・ロックは一覧の行で操作する(名前 = F2 / 右クリック「Rename」、表示・ロック = 行のアイコン。
                // アウトライナーと同じ)。詳細に二重に出さない。
                builder.HideProperty(nameof(TerrainLayerProperties.Name));
                builder.HideProperty(nameof(TerrainLayerProperties.Visible));
                builder.HideProperty(nameof(TerrainLayerProperties.Locked));

                string? note = layer.Kind switch
                {
                    TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches =>
                        "スプライン / パッチから生成されるレイヤー。変更は自動で cook し直して地形に反映されます(保存は不要・数秒)",
                    TerrainEditLayerKind.Procedural =>
                        "侵食などの生成結果を持つレイヤー。ブラシでは描けません(表示・不透明度の変更はすぐ反映)",
                    _ => null,
                };
                if (layer.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches)
                {
                    builder.HideProperty(nameof(TerrainLayerProperties.HeightAlpha));
                    builder.HideCategory(TerrainLayerProperties.AdvancedCategoryName);
                }
                if (note != null)
                {
                    builder.EditCategory(TerrainLayerProperties.CategoryName)
                        .AddCustomRow("KindNote")
                        .SortOrder(-1)
                        .WholeRowContent(new TextBlock
                        {
                            Text = note,
                            TextWrapping = TextWrapping.Wrap,
                            Opacity = 0.7,
                            Margin = new Avalonia.Thickness(8, 4),
                        });
                }
            }
        }
    }

    /// <summary>
    /// Terrain パネルの「選択中の行」(Field のスタック。TerrainFields.md §3.1)の出し分け。見出しに行の名前、参照の行だけ参照元と範囲を出し、
    /// 手描き / ボリュームの行は案内だけ(値はブラシ / ボリュームの詳細で変える)。
    /// </summary>
    internal sealed class TerrainFieldRowDetailsRegistration : IDetailCustomizationRegistration
    {
        public TypeId ClassId => ConfigReflector.TypeIdOf(typeof(TerrainFieldRowProperties));

        public IDetailCustomization Create() => new Customization();

        private sealed class Customization : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                if (builder.SelectedTargets.Count != 1
                    || (builder.SelectedTargets[0] as NativeTarget)?.Instance is not TerrainFieldRowProperties props)
                {
                    return;
                }
                TerrainFieldRow row = props.Row;
                string name = string.IsNullOrEmpty(row.Name) ? TerrainLayerStacks.DefaultName(row) : row.Name;
                builder.EditCategory(TerrainFieldRowProperties.CategoryName, $"選択中の行: {name}", sortOrder: 0);
                string? note = null;
                if (row.Kind != TerrainFieldRowKind.Reference)
                {
                    builder.HideProperty(nameof(TerrainFieldRowProperties.Source));
                    builder.HideProperty(nameof(TerrainFieldRowProperties.InMin));
                    builder.HideProperty(nameof(TerrainFieldRowProperties.InMax));
                    builder.HideProperty(nameof(TerrainFieldRowProperties.OutMin));
                    builder.HideProperty(nameof(TerrainFieldRowProperties.OutMax));
                    note = row.Kind == TerrainFieldRowKind.Paint
                        ? "手描きの行。ブラシで塗る = 塗る値で上書き / 消す = 0 で上書き / 修正を消す = 下の結果に戻す。一番上の手描きの行がブラシの書き込み先"
                        : "地形ボリューム(Terrain Patch)が塗る値。形と値はレベルのボリュームの詳細で変える";
                }
                if (note != null)
                {
                    builder.EditCategory(TerrainFieldRowProperties.CategoryName)
                        .AddCustomRow("KindNote")
                        .SortOrder(-1)
                        .WholeRowContent(new TextBlock
                        {
                            Text = note,
                            TextWrapping = TextWrapping.Wrap,
                            Opacity = 0.7,
                            Margin = new Avalonia.Thickness(8, 4),
                        });
                }
            }
        }
    }
}
