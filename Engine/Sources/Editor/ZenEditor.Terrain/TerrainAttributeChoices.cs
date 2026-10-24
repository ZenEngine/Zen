using System;
using System.Collections.Generic;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// 属性表(§13.11)と「ブラシの書き込み先(ペイントスロット)」/「パネルの選択(属性の添字)」の対応。
    /// Vector2 は 2 スロットを占めるが選択肢としては 1 つ(先頭スロット)。
    /// </summary>
    public static class TerrainAttributeChoices
    {
        /// <summary>選択肢に出す属性(有効なものだけ・表の順)。</summary>
        public static List<TerrainAttribute> Choices(TerrainAttributeTable table)
        {
            var list = new List<TerrainAttribute>();
            foreach (TerrainAttribute a in table.Attributes)
            {
                if (a.IsValid)
                {
                    list.Add(a);
                }
            }
            return list;
        }

        /// <summary>パネルの表示名("Density"・"Flow (Vector2)"・"Ecotope (Id)")。</summary>
        public static string[] DisplayNames(TerrainAttributeTable table)
        {
            List<TerrainAttribute> choices = Choices(table);
            var names = new string[choices.Count];
            for (int i = 0; i < names.Length; i++)
            {
                names[i] = DisplayName(choices[i]);
            }
            return names;
        }

        public static string DisplayName(TerrainAttribute a) =>
            a.Kind == TerrainAttributeKind.Weight ? a.Name : $"{a.Name} ({a.Kind})";

        public static TerrainAttribute? AttributeOfIndex(TerrainAttributeTable table, int index)
        {
            List<TerrainAttribute> choices = Choices(table);
            return index >= 0 && index < choices.Count ? choices[index] : null;
        }

        /// <summary>属性の添字 → 先頭スロット(範囲外は循環。表が空なら添字をそのままスロットに)。</summary>
        public static int SlotOfIndex(TerrainAttributeTable table, int index)
        {
            List<TerrainAttribute> choices = Choices(table);
            if (choices.Count == 0)
            {
                return Math.Clamp(index, 0, TerrainAttributeTable.PaintSlotCount - 1);
            }
            int wrapped = ((index % choices.Count) + choices.Count) % choices.Count;
            return choices[wrapped].Slot;
        }

        /// <summary>スロット → 属性の添字(Vector2 の 2 番目のスロットも同じ属性)。属性が無ければ -1。</summary>
        public static int IndexOfSlot(TerrainAttributeTable table, int slot)
        {
            List<TerrainAttribute> choices = Choices(table);
            for (int i = 0; i < choices.Count; i++)
            {
                if (slot >= choices[i].Slot && slot < choices[i].Slot + choices[i].SlotCount)
                {
                    return i;
                }
            }
            return -1;
        }
    }
}
