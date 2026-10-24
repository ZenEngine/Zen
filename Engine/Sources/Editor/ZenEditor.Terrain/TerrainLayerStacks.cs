using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>スタックの行の種類(見た目: 手描き = ペン / 生成物 = 歯車・水色 / 取り込み = 取り込みの印)。</summary>
    public enum TerrainStackRowKind : byte
    {
        Paint,
        Generated,
        Imported,
    }

    /// <summary>
    /// Field / マテリアルのスタックの 1 行(Docs/Design/TerrainFields.md §3)。高さのレイヤー行と同じ部品(目・錠・種類・名前・状態)で出す。
    /// Visible = 目の状態。Contributes = 実際に合成へ効いているか(false なら名前を薄くして Status で理由を出す)。
    /// Model = Field の行の実体(選んだ行の詳細パネル用。暗黙のボリューム・マテリアルの行は null)。
    /// </summary>
    public sealed record TerrainStackRow(
        string Key, string Name, TerrainStackRowKind Kind, bool Visible, bool Contributes, bool Locked, bool CanToggleLock,
        bool IsTarget, string Status, string Tip, TerrainFieldRow? Model = null);

    /// <summary>行の操作(目 / 錠)。</summary>
    public enum TerrainStackToggle : byte
    {
        Visible,
        Lock,
    }

    /// <summary>
    /// Field のスタックの組み立てと操作(Docs/Design/TerrainFields.md §3)。行の実体は <see cref="TerrainAsset.FieldRows"/>。
    /// - 表示は上ほど後に適用(高さのレイヤー一覧と同じ向き)。
    /// - ブラシの書き込み先 = その Field の**一番上の手描きの行**(無ければ塗り始めに一番上へ作る = <see cref="EnsurePaintRow"/>)。
    /// - ボリュームの明示の行が無く、その Field を塗るボリュームがあれば、最上段に暗黙の行を出す(cook も同じ = TerrainFieldPlan)。
    ///   暗黙の行の目を押すと、その位置に明示の行を作る。
    /// マテリアルのスタック(編集層に同梱のマテリアル)は TerrainFields.md §9 で捨てる過渡の表示。
    /// </summary>
    public static class TerrainLayerStacks
    {
        public const string MaterialBaseKey = "material-base";

        public static string RowKey(Guid rowId) => $"row:{rowId:N}";
        public static string ImplicitVolumesKey(Guid fieldId) => $"implicit-volumes:{fieldId:N}";
        public static string MaterialKey(Guid layerId) => $"material:{layerId:N}";

        public const string DefaultPaintRowName = "手描き";

        /// <summary>ブラシの書き込み先の行(一番上の手描きの行。無ければ −1)。</summary>
        public static int PaintRowIndex(TerrainAsset asset, Guid fieldId)
        {
            for (int i = asset.FieldRows.Count - 1; i >= 0; i--)
            {
                TerrainFieldRow row = asset.FieldRows[i];
                if (row.FieldId == fieldId && row.Kind == TerrainFieldRowKind.Paint)
                {
                    return i;
                }
            }
            return -1;
        }

        /// <summary>書き込み先の手描きの行を返す(無ければ一番上に作る)。created = 作ったか(Undo 用)。</summary>
        public static int EnsurePaintRow(TerrainAsset asset, Guid fieldId, out bool created)
        {
            int index = PaintRowIndex(asset, fieldId);
            created = index < 0;
            if (created)
            {
                asset.InsertFieldRow(asset.FieldRows.Count, new TerrainFieldRow { FieldId = fieldId, Kind = TerrainFieldRowKind.Paint, Name = DefaultPaintRowName });
                index = asset.FieldRows.Count - 1;
            }
            return index;
        }

        /// <summary>Field に塗れない理由(None = 塗れる。書き込み先の手描きの行がまだ無い = 塗り始めに作るので塗れる)。</summary>
        public static TerrainBrushBlockReason PaintBlockReason(TerrainAsset asset, Guid fieldId)
        {
            int index = PaintRowIndex(asset, fieldId);
            if (index < 0)
            {
                return TerrainBrushBlockReason.None;
            }
            TerrainFieldRow row = asset.FieldRows[index];
            return row.Locked ? TerrainBrushBlockReason.Locked : !row.Visible ? TerrainBrushBlockReason.Hidden : TerrainBrushBlockReason.None;
        }

        /// <summary>塗れない理由の表示(None = 空)。</summary>
        public static string DescribePaintBlock(TerrainBrushBlockReason reason) => reason switch
        {
            TerrainBrushBlockReason.None => string.Empty,
            TerrainBrushBlockReason.Locked => "ロック中",
            TerrainBrushBlockReason.Hidden => "非表示",
            _ => "塗れない",
        };

        private static int VolumeCount(TerrainAsset asset, TerrainAttribute attribute)
        {
            int count = 0;
            foreach (TerrainPatch p in asset.Patches)
            {
                if (p.PaintSlot >= attribute.Slot && p.PaintSlot < attribute.Slot + attribute.SlotCount)
                {
                    count++;
                }
            }
            return count;
        }

        /// <summary>Field のスタック(上 = 後に適用)。</summary>
        public static List<TerrainStackRow> BuildAttributeStack(TerrainAsset asset, TerrainAttribute attribute)
        {
            var rows = new List<TerrainStackRow>();
            List<int> indices = asset.FieldRowIndices(attribute.Id);
            int volumes = VolumeCount(asset, attribute);
            int target = PaintRowIndex(asset, attribute.Id);
            if (volumes > 0 && !indices.Exists(i => asset.FieldRows[i].Kind == TerrainFieldRowKind.Volumes))
            {
                rows.Add(new TerrainStackRow(ImplicitVolumesKey(attribute.Id), "ボリューム", TerrainStackRowKind.Generated,
                    Visible: true, Contributes: true, Locked: true, CanToggleLock: false, IsTarget: false, Status: $"{volumes} 個", Tip: VolumesTip));
            }
            for (int k = indices.Count - 1; k >= 0; k--)
            {
                int i = indices[k];
                TerrainFieldRow row = asset.FieldRows[i];
                string name = string.IsNullOrEmpty(row.Name) ? DefaultName(row) : row.Name;
                switch (row.Kind)
                {
                    case TerrainFieldRowKind.Paint:
                    {
                        (AssetBulkData? _, AssetBulkData? strength) = asset.FieldRowBulks(i);
                        bool painted = strength != null && strength.RawSize > 0;
                        bool isTarget = i == target;
                        string status = row.Locked ? "ロック中" : !row.Visible ? "非表示" : painted ? string.Empty : "未塗り";
                        if (isTarget && (row.Locked || !row.Visible))
                        {
                            status += "・塗れません";
                        }
                        rows.Add(new TerrainStackRow(RowKey(row.Id), name, TerrainStackRowKind.Paint, row.Visible, row.Visible && painted,
                            row.Locked, CanToggleLock: true, isTarget, status,
                            "手描き(目標値 + 強さの上書き)。塗る = その値へ上書き / 消す = 0 で上書き / 修正を消す = 下の結果に戻す", row));
                        break;
                    }
                    case TerrainFieldRowKind.Reference:
                    {
                        TerrainFieldSources.Source? source = TerrainFieldSources.Find(row.Source);
                        string status = source == null ? $"参照元 \"{row.Source}\" がありません"
                            : $"{source.Name} {Format(row.InMin)}〜{Format(row.InMax)} {source.Unit} → {Format(row.OutMin)}〜{Format(row.OutMax)}";
                        rows.Add(new TerrainStackRow(RowKey(row.Id), name, TerrainStackRowKind.Generated, row.Visible, row.Visible && source != null,
                            Locked: true, CanToggleLock: false, IsTarget: false, status,
                            "参照: 他の Field の値を範囲で変換して上書きする(地形を変えると追従する。手では描けない)", row));
                        break;
                    }
                    default:
                        rows.Add(new TerrainStackRow(RowKey(row.Id), name, TerrainStackRowKind.Generated, row.Visible, row.Visible && volumes > 0,
                            Locked: true, CanToggleLock: false, IsTarget: false, volumes > 0 ? $"{volumes} 個" : "なし", VolumesTip, row));
                        break;
                }
            }
            return rows;
        }

        private const string VolumesTip = "地形ボリューム(Terrain Patch)が塗る値(優先度の順で上書き。生成物 = 手では描けない。形と値はボリュームの詳細で変える)";

        private static string Format(float v) => v.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture);

        public static string DefaultName(TerrainFieldRow row) => row.Kind switch
        {
            TerrainFieldRowKind.Paint => DefaultPaintRowName,
            TerrainFieldRowKind.Reference => string.IsNullOrEmpty(row.Source) ? "参照" : $"参照: {row.Source}",
            _ => "ボリューム",
        };

        /// <summary>マテリアルのスタック(上 = 後に適用。編集層の逆順 → 最後に取り込み ID マップ)。TerrainFields.md §9 で捨てる過渡の表示。</summary>
        public static List<TerrainStackRow> BuildMaterialStack(TerrainAsset asset)
        {
            var rows = new List<TerrainStackRow>(asset.EditLayers.Count + 1);
            bool anyPatchMaterial = asset.Patches.Exists(p => p.MaterialId != 255);
            bool anySplineMaterial = asset.Splines.Exists(s => s.MaterialId != 255);
            for (int i = asset.EditLayers.Count - 1; i >= 0; i--)
            {
                TerrainEditLayer layer = asset.EditLayers[i];
                bool hasMaterial = layer.Kind switch
                {
                    TerrainEditLayerKind.Patches => anyPatchMaterial,
                    TerrainEditLayerKind.Splines => anySplineMaterial,
                    _ => i < asset.EditLayerMaterialIds.Count && asset.EditLayerMaterialIds[i] is { } ids && ids.RawSize > 0,
                };
                string status = !layer.Visible ? "レイヤー非表示"
                    : !hasMaterial ? "マテリアルなし"
                    : layer.WeightAlpha <= 0.0f ? "重み 0"
                    : string.Empty;
                bool contributes = layer.MaterialVisible && layer.Visible && hasMaterial && layer.WeightAlpha > 0.0f;
                string name = string.IsNullOrEmpty(layer.Name) ? "(無名のレイヤー)" : layer.Name;
                rows.Add(new TerrainStackRow(MaterialKey(layer.Id), name,
                    layer.Kind == TerrainEditLayerKind.Paint ? TerrainStackRowKind.Paint : TerrainStackRowKind.Generated,
                    layer.MaterialVisible, contributes, layer.Locked, CanToggleLock: true, IsTarget: false, status,
                    "このレイヤーのマテリアル ID の寄与(目 = マテリアルだけ外す。高さはそのまま)。錠と順序は形のレイヤー一覧と共通"));
            }
            bool imported = asset.MaterialIdFile != null;
            rows.Add(new TerrainStackRow(MaterialBaseKey,
                string.IsNullOrEmpty(asset.MaterialIdFileName) ? "取り込み ID マップ" : $"取り込み ID マップ ({asset.MaterialIdFileName})",
                TerrainStackRowKind.Imported, asset.MaterialBaseVisible, asset.MaterialBaseVisible && imported,
                Locked: true, CanToggleLock: false, IsTarget: false,
                Status: imported ? string.Empty : "未取り込み(全 0)",
                Tip: "取り込んだマテリアル ID マップ(土台)。非表示 = 取り込み無しと同じ(全 0 から)"));
            return rows;
        }

        /// <summary>行の追加(Field の一番上)。戻り値 = (Undo, Redo, 見出し, 追加した行)。</summary>
        public static (Action Undo, Action Redo, string Label, TerrainFieldRow Row) AddRow(TerrainAsset asset, TerrainFieldRow row)
        {
            int index = asset.FieldRows.Count;
            void Add() => asset.InsertFieldRow(index, row);
            void Remove()
            {
                int i = asset.IndexOfFieldRow(row.Id);
                if (i >= 0)
                {
                    asset.TakeFieldRow(i);
                }
            }
            Add();
            return (Remove, Add, "Add Terrain Field Row", row);
        }

        /// <summary>行の削除(bulk も一緒に)。戻り値 = (Undo, Redo, 見出し)(無ければ null)。</summary>
        public static (Action Undo, Action Redo, string Label)? RemoveRow(TerrainAsset asset, Guid rowId)
        {
            int index = asset.IndexOfFieldRow(rowId);
            if (index < 0)
            {
                return null;
            }
            TerrainAsset.RemovedFieldRow removed = asset.TakeFieldRow(index)!;
            void Restore() => asset.InsertFieldRow(removed.Index, removed.Row, removed.Target, removed.Strength);
            void Remove()
            {
                int i = asset.IndexOfFieldRow(rowId);
                if (i >= 0)
                {
                    asset.TakeFieldRow(i);
                }
            }
            return (Restore, Remove, "Delete Terrain Field Row");
        }

        /// <summary>
        /// 行を同じ Field の中で 1 つ上(+1 = 後に適用)/ 下(−1)へ動かす(FieldRows の中で隣の同じ Field の行と入れ替える)。動かなければ null。
        /// </summary>
        public static (Action Undo, Action Redo, string Label)? MoveRow(TerrainAsset asset, Guid rowId, int direction)
        {
            int index = asset.IndexOfFieldRow(rowId);
            if (index < 0 || direction == 0)
            {
                return null;
            }
            Guid field = asset.FieldRows[index].FieldId;
            int other = -1;
            for (int i = index + Math.Sign(direction); i >= 0 && i < asset.FieldRows.Count; i += Math.Sign(direction))
            {
                if (asset.FieldRows[i].FieldId == field)
                {
                    other = i;
                    break;
                }
            }
            if (other < 0)
            {
                return null;
            }
            Guid otherId = asset.FieldRows[other].Id;
            void Swap()
            {
                int a = asset.IndexOfFieldRow(rowId), b = asset.IndexOfFieldRow(otherId);
                if (a < 0 || b < 0)
                {
                    return;
                }
                TerrainAsset.RemovedFieldRow ra = asset.TakeFieldRow(Math.Max(a, b))!;
                TerrainAsset.RemovedFieldRow rb = asset.TakeFieldRow(Math.Min(a, b))!;
                asset.InsertFieldRow(rb.Index, ra.Row, ra.Target, ra.Strength);
                asset.InsertFieldRow(ra.Index, rb.Row, rb.Target, rb.Strength);
            }
            Swap();
            return (Swap, Swap, direction > 0 ? "Move Terrain Field Row Up" : "Move Terrain Field Row Down");
        }

        /// <summary>行の目 / 錠を切り替える。戻り値 = (Undo, Redo, 見出し)(変わらなければ null)。</summary>
        public static (Action Undo, Action Redo, string Label)? Toggle(TerrainAsset asset, string key, TerrainStackToggle what)
        {
            if (key == MaterialBaseKey)
            {
                if (what != TerrainStackToggle.Visible)
                {
                    return null;
                }
                bool before = asset.MaterialBaseVisible;
                asset.MaterialBaseVisible = !before;
                return (() => asset.MaterialBaseVisible = before, () => asset.MaterialBaseVisible = !before,
                    before ? "Hide Terrain Material Base" : "Show Terrain Material Base");
            }
            if (key.StartsWith("material:", StringComparison.Ordinal))
            {
                if (!Guid.TryParseExact(key.Substring("material:".Length), "N", out Guid layerId))
                {
                    return null;
                }
                TerrainEditLayer? layer = asset.EditLayers.Find(l => l.Id == layerId);
                if (layer == null)
                {
                    return null;
                }
                if (what == TerrainStackToggle.Visible)
                {
                    bool before = layer.MaterialVisible;
                    layer.MaterialVisible = !before;
                    return (() => layer.MaterialVisible = before, () => layer.MaterialVisible = !before,
                        before ? "Hide Terrain Layer Material" : "Show Terrain Layer Material");
                }
                bool lockedBefore = layer.Locked;
                layer.Locked = !lockedBefore;
                return (() => layer.Locked = lockedBefore, () => layer.Locked = !lockedBefore,
                    lockedBefore ? "Unlock Terrain Layer" : "Lock Terrain Layer");
            }
            if (key.StartsWith("implicit-volumes:", StringComparison.Ordinal))
            {
                // 暗黙のボリュームの行を、同じ位置(最上段)に明示の行として作ってから非表示にする(錠は無い)。
                if (what != TerrainStackToggle.Visible || !Guid.TryParseExact(key.Substring("implicit-volumes:".Length), "N", out Guid fieldId))
                {
                    return null;
                }
                var row = new TerrainFieldRow { FieldId = fieldId, Kind = TerrainFieldRowKind.Volumes, Name = "ボリューム", Visible = false };
                void Add() => asset.InsertFieldRow(asset.FieldRows.Count, row);
                void Remove()
                {
                    int i = asset.IndexOfFieldRow(row.Id);
                    if (i >= 0)
                    {
                        asset.TakeFieldRow(i);
                    }
                }
                Add();
                return (Remove, Add, "Hide Terrain Field Volumes");
            }
            if (key.StartsWith("row:", StringComparison.Ordinal) && Guid.TryParseExact(key.Substring("row:".Length), "N", out Guid rowId))
            {
                int index = asset.IndexOfFieldRow(rowId);
                if (index < 0)
                {
                    return null;
                }
                TerrainFieldRow row = asset.FieldRows[index];
                if (what == TerrainStackToggle.Visible)
                {
                    bool before = row.Visible;
                    row.Visible = !before;
                    return (() => row.Visible = before, () => row.Visible = !before, before ? "Hide Terrain Field Row" : "Show Terrain Field Row");
                }
                if (row.Kind != TerrainFieldRowKind.Paint)
                {
                    return null; // 生成物は常に手で描けない(錠は飾り)
                }
                bool lockedBefore = row.Locked;
                row.Locked = !lockedBefore;
                return (() => row.Locked = lockedBefore, () => row.Locked = !lockedBefore, lockedBefore ? "Unlock Terrain Field Row" : "Lock Terrain Field Row");
            }
            return null;
        }
    }
}
