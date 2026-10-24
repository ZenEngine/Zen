using System;
using System.Collections.Generic;
using ZenEditor.Placement.Reference;
using ZenEditor.Terrain;

namespace ZenEditor.PlacementEditor.ViewModels
{
    /// <summary>
    /// WorldData / Distance ノードの層の選択肢(§13.11)。派生層は <see cref="Attribute"/> が空で <see cref="Layer"/> が層 index、
    /// 名前付き属性は <see cref="Attribute"/> に名前・<see cref="Component"/> に成分(Vector2 の x/y)・<see cref="Layer"/> に
    /// 今の表で解決したスロット(表示と旧読み手の fallback)。
    /// </summary>
    public sealed record PlacementLayerChoice(string Display, int Layer, string Attribute, int Component)
    {
        public override string ToString() => Display;

        /// <summary>派生層(Paint0..3 を除く)+ 属性表の属性(有効なもの・表の順)。</summary>
        public static IReadOnlyList<PlacementLayerChoice> Build(TerrainAttributeTable table)
        {
            var list = new List<PlacementLayerChoice>();
            foreach (PlacementWorldDataLayer layer in Enum.GetValues<PlacementWorldDataLayer>())
            {
                if (layer == PlacementWorldDataLayer.None || IsPaint(layer))
                {
                    continue;
                }
                list.Add(new PlacementLayerChoice(layer.ToString(), (int)layer, string.Empty, 0));
            }
            foreach (TerrainAttribute a in TerrainAttributeChoices.Choices(table))
            {
                if (a.Kind == TerrainAttributeKind.Vector2)
                {
                    list.Add(new PlacementLayerChoice($"{a.Name}.x (Vector2)", TerrainAttributeTable.GpuSlotBase + a.Slot, a.Name, 0));
                    list.Add(new PlacementLayerChoice($"{a.Name}.y (Vector2)", TerrainAttributeTable.GpuSlotBase + a.Slot + 1, a.Name, 1));
                }
                else
                {
                    list.Add(new PlacementLayerChoice(TerrainAttributeChoices.DisplayName(a), TerrainAttributeTable.GpuSlotBase + a.Slot, a.Name, 0));
                }
            }
            return list;
        }

        private static bool IsPaint(PlacementWorldDataLayer layer) =>
            layer is PlacementWorldDataLayer.Paint0 or PlacementWorldDataLayer.Paint1 or PlacementWorldDataLayer.Paint2 or PlacementWorldDataLayer.Paint3;
    }
}
