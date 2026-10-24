using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>ブラシが選んだ層に書けない理由(Docs/Design/ProceduralLandscape.md §8.2 (b))。</summary>
    public enum TerrainBrushBlockReason : byte
    {
        None = 0,

        /// <summary>Paint 層が 1 枚もない。</summary>
        NoPaintLayer,

        /// <summary>ロック中。</summary>
        Locked,

        /// <summary>非表示(cooked に寄与していない層へ書くと、セッション開始時の base 補正が合わない)。</summary>
        Hidden,

        /// <summary>高さの寄与率が 0(彫っても何も見えない)。</summary>
        ZeroHeightAlpha,

        /// <summary>Paint 以外(侵食・スプライン・パッチの生成物)。選べるが描けない。</summary>
        NotPaint,
    }

    /// <summary>ブラシの書き込み先(層と、書けないならその理由)。</summary>
    public readonly record struct TerrainBrushTarget(TerrainEditLayer? Layer, TerrainBrushBlockReason Reason)
    {
        public bool CanWrite => Layer != null && Reason == TerrainBrushBlockReason.None;
    }

    /// <summary>
    /// ブラシの書き込み先の決め方(Docs/Design/ProceduralLandscape.md §8.2 (b))。選択はエディタの状態で、適用時に決め直さない。
    /// 書ける条件 = Paint かつ ロックなし かつ 表示中 かつ HeightAlpha ≠ 0。
    /// </summary>
    public static class TerrainBrushTargeting
    {
        public static TerrainBrushBlockReason Check(TerrainEditLayer layer)
        {
            if (layer.Kind != TerrainEditLayerKind.Paint)
            {
                return TerrainBrushBlockReason.NotPaint;
            }
            if (layer.Locked)
            {
                return TerrainBrushBlockReason.Locked;
            }
            if (!layer.Visible)
            {
                return TerrainBrushBlockReason.Hidden;
            }
            return layer.HeightAlpha == 0.0f ? TerrainBrushBlockReason.ZeroHeightAlpha : TerrainBrushBlockReason.None;
        }

        public static TerrainEditLayer? FindLayer(TerrainAsset terrain, Guid id)
        {
            if (id == Guid.Empty)
            {
                return null;
            }
            foreach (TerrainEditLayer layer in terrain.EditLayers)
            {
                if (layer.Id == id)
                {
                    return layer;
                }
            }
            return null;
        }

        /// <summary>
        /// 書き込み先を決める。<paramref name="current"/> が存在する層なら、書けなくても(Paint 以外でも)**それを保つ**
        /// (別の層へ黙って切り替えない。理由を返す)。空・削除済みなら、最初の書ける Paint 層 → 無ければ最初の Paint 層(理由つき)。
        /// Paint 層が 1 枚もなければ Layer = null。
        /// </summary>
        public static TerrainBrushTarget Resolve(TerrainAsset terrain, Guid current)
        {
            TerrainEditLayer? selected = FindLayer(terrain, current);
            if (selected != null)
            {
                return new TerrainBrushTarget(selected, Check(selected));
            }
            TerrainEditLayer? firstPaint = null;
            foreach (TerrainEditLayer layer in terrain.EditLayers)
            {
                if (layer.Kind != TerrainEditLayerKind.Paint)
                {
                    continue;
                }
                if (Check(layer) == TerrainBrushBlockReason.None)
                {
                    return new TerrainBrushTarget(layer, TerrainBrushBlockReason.None);
                }
                firstPaint ??= layer;
            }
            return firstPaint != null
                ? new TerrainBrushTarget(firstPaint, Check(firstPaint))
                : new TerrainBrushTarget(null, TerrainBrushBlockReason.NoPaintLayer);
        }

        /// <summary>ツールバーに出す文言。</summary>
        public static string Describe(TerrainBrushTarget target)
        {
            if (target.Layer == null)
            {
                return "描けるレイヤーがありません(+ で Paint レイヤーを追加)";
            }
            string name = string.IsNullOrEmpty(target.Layer.Name) ? "(無名のレイヤー)" : target.Layer.Name;
            return target.Reason switch
            {
                TerrainBrushBlockReason.None => $"編集中: {name}",
                TerrainBrushBlockReason.Locked => $"編集中: {name}(ロック中・描けません)",
                TerrainBrushBlockReason.Hidden => $"編集中: {name}(非表示・描けません)",
                TerrainBrushBlockReason.ZeroHeightAlpha => $"編集中: {name}(不透明度 0・描けません)",
                TerrainBrushBlockReason.NotPaint => $"編集中: {name}(生成物・描けません)",
                _ => $"編集中: {name}(描けません)",
            };
        }

        /// <summary>既存の層名と重ならない名前(base, base 2, base 3, …)。</summary>
        public static string UniqueLayerName(TerrainAsset terrain, string baseName)
        {
            string name = baseName;
            for (int n = 2; terrain.EditLayers.Exists(l => l.Name == name); n++)
            {
                name = $"{baseName} {n}";
            }
            return name;
        }
    }
}
