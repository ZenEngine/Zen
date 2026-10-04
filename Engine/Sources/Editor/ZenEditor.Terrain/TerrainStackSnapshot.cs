using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// 地形のスタック(Field の行 + 編集層。それぞれ同じ添字の bulk つき)の状態の写し。op(terrain.paint / layers / field-rows)の
    /// Undo に使う: 変更の前後で <see cref="Capture"/> し、Undo = 前を <see cref="Restore"/>、Redo = 後を <see cref="Restore"/>。
    /// 行 / 層の**実体は同じものを使い回す**(パネルやブラシが id と実体で引いているため)。値だけ写しから書き戻す。
    /// bulk は差し替えで更新される(中身を書き換えない)ので参照で持つ = 写しは軽い。
    /// </summary>
    public sealed class TerrainStackSnapshot
    {
        private readonly List<(TerrainFieldRow Row, TerrainFieldRow Values, AssetBulkData? Target, AssetBulkData? Strength)> _rows = new();
        private readonly List<(TerrainEditLayer Layer, TerrainEditLayer Values, AssetBulkData? Height, AssetBulkData? Ids, AssetBulkData? Weights)> _layers = new();

        private TerrainStackSnapshot()
        {
        }

        public static TerrainStackSnapshot Capture(TerrainAsset asset)
        {
            var snapshot = new TerrainStackSnapshot();
            for (int i = 0; i < asset.FieldRows.Count; i++)
            {
                TerrainFieldRow row = asset.FieldRows[i];
                (AssetBulkData? target, AssetBulkData? strength) = asset.FieldRowBulks(i);
                snapshot._rows.Add((row, row.Clone(), target, strength));
            }
            for (int i = 0; i < asset.EditLayers.Count; i++)
            {
                TerrainEditLayer layer = asset.EditLayers[i];
                snapshot._layers.Add((layer, CloneLayer(layer), ElementOrNull(asset.EditLayerHeightDeltas, i),
                    ElementOrNull(asset.EditLayerMaterialIds, i), ElementOrNull(asset.EditLayerMaterialWeights, i)));
            }
            return snapshot;
        }

        /// <summary>
        /// <paramref name="other"/> には無い bulk(= 相手の状態では地形から外れているもの)を、いま読み込んで手元に持つ。
        /// bulk はファイルの位置を指す遅延読みなので、外れた bulk は次の保存でファイルから消え、後から読めなくなる(Undo で戻しても
        /// 中身が無い)。**確定(保存)の前に**、前後の写しで互いに呼ぶ。地形に残る bulk は保存が読み込むので触らない。
        /// </summary>
        public void PinBulksNotIn(TerrainStackSnapshot other)
        {
            var kept = new HashSet<AssetBulkData>(ReferenceEqualityComparer.Instance);
            foreach (AssetBulkData? bulk in other.Bulks())
            {
                if (bulk != null)
                {
                    kept.Add(bulk);
                }
            }
            foreach (AssetBulkData? bulk in Bulks())
            {
                if (bulk != null && !kept.Contains(bulk))
                {
                    bulk.Load();
                }
            }
        }

        private IEnumerable<AssetBulkData?> Bulks()
        {
            foreach ((_, _, AssetBulkData? target, AssetBulkData? strength) in _rows)
            {
                yield return target;
                yield return strength;
            }
            foreach ((_, _, AssetBulkData? height, AssetBulkData? ids, AssetBulkData? weights) in _layers)
            {
                yield return height;
                yield return ids;
                yield return weights;
            }
        }

        /// <summary>写した時点の並び・値・bulk へ戻す(リストの実体は差し替えない)。</summary>
        public void Restore(TerrainAsset asset)
        {
            asset.FieldRows.Clear();
            asset.FieldRowTargets.Clear();
            asset.FieldRowStrengths.Clear();
            foreach ((TerrainFieldRow row, TerrainFieldRow values, AssetBulkData? target, AssetBulkData? strength) in _rows)
            {
                CopyRow(values, row);
                asset.FieldRows.Add(row);
                asset.FieldRowTargets.Add(target!);
                asset.FieldRowStrengths.Add(strength!);
            }
            asset.EditLayers.Clear();
            asset.EditLayerHeightDeltas.Clear();
            asset.EditLayerMaterialIds.Clear();
            asset.EditLayerMaterialWeights.Clear();
            foreach ((TerrainEditLayer layer, TerrainEditLayer values, AssetBulkData? height, AssetBulkData? ids, AssetBulkData? weights) in _layers)
            {
                CopyLayer(values, layer);
                asset.EditLayers.Add(layer);
                asset.EditLayerHeightDeltas.Add(height!);
                asset.EditLayerMaterialIds.Add(ids!);
                asset.EditLayerMaterialWeights.Add(weights!);
            }
        }

        private static AssetBulkData? ElementOrNull(List<AssetBulkData> list, int index) => index < list.Count ? list[index] : null;

        private static void CopyRow(TerrainFieldRow from, TerrainFieldRow to)
        {
            to.Id = from.Id;
            to.FieldId = from.FieldId;
            to.Kind = from.Kind;
            to.Name = from.Name;
            to.Visible = from.Visible;
            to.Locked = from.Locked;
            to.Source = from.Source;
            to.InMin = from.InMin;
            to.InMax = from.InMax;
            to.OutMin = from.OutMin;
            to.OutMax = from.OutMax;
        }

        private static TerrainEditLayer CloneLayer(TerrainEditLayer from)
        {
            var copy = new TerrainEditLayer();
            CopyLayer(from, copy);
            return copy;
        }

        private static void CopyLayer(TerrainEditLayer from, TerrainEditLayer to)
        {
            to.Id = from.Id;
            to.Name = from.Name;
            to.Kind = from.Kind;
            to.Visible = from.Visible;
            to.Locked = from.Locked;
            to.HeightAlpha = from.HeightAlpha;
            to.WeightAlpha = from.WeightAlpha;
            to.MaterialVisible = from.MaterialVisible;
            to.HeightUnit = from.HeightUnit;
        }
    }
}
