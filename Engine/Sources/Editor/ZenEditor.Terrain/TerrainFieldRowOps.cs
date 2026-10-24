using System;
using System.Collections.Generic;
using System.Globalization;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// <c>terrain.field-rows</c> op の中身(Docs/Design/TerrainFields.md §3。headless / エディタ共通)。Field のスタックの行を
    /// 一覧・追加(手描き / 参照)・変更(表示 / ロック / 名前 / 参照の範囲)・並べ替え・削除する。エラーは InvalidOperationException。
    /// </summary>
    public static class TerrainFieldRowOps
    {
        public sealed record RowDto(string Id, string Field, string Kind, string Name, bool Visible, bool Locked,
            string Source, double InMin, double InMax, double OutMin, double OutMax, int Order);

        /// <summary>変更の指定(null = 変えない)。Set / Remove / Move = 行の id(32 桁 / 標準形)か、Attribute の中の行の名前。</summary>
        public sealed record Edit(
            string? Attribute = null, bool AddPaint = false, string? AddReference = null, string? Set = null,
            bool? Visible = null, bool? Locked = null, string? Rename = null,
            double? InMin = null, double? InMax = null, double? OutMin = null, double? OutMax = null,
            string? Remove = null, string? MoveUp = null, string? MoveDown = null);

        /// <summary>行の一覧(attribute 指定 = その Field だけ。並び = 合成順 = 下から)。</summary>
        public static List<RowDto> List(TerrainAsset asset, TerrainAttributeTable table, string? attribute = null)
        {
            TerrainAttribute? only = string.IsNullOrWhiteSpace(attribute) ? null : Resolve(table, attribute);
            var list = new List<RowDto>();
            int order = 0;
            foreach (TerrainFieldRow row in asset.FieldRows)
            {
                if (only != null && row.FieldId != only.Id)
                {
                    continue;
                }
                string field = table.FindById(row.FieldId)?.Name ?? row.FieldId.ToString("N");
                list.Add(new RowDto(row.Id.ToString("N"), field, row.Kind.ToString(), string.IsNullOrEmpty(row.Name) ? TerrainLayerStacks.DefaultName(row) : row.Name,
                    row.Visible, row.Locked, row.Source, row.InMin, row.InMax, row.OutMin, row.OutMax, order++));
            }
            return list;
        }

        /// <summary>変更を当てる。戻り値 = 変えたことの短い記述(空 = 変更なし)。</summary>
        public static List<string> Apply(TerrainAsset asset, TerrainAttributeTable table, Edit edit)
        {
            var changed = new List<string>();
            TerrainAttribute? field = string.IsNullOrWhiteSpace(edit.Attribute) ? null : Resolve(table, edit.Attribute);
            if (edit.AddPaint)
            {
                TerrainAttribute f = field ?? throw new InvalidOperationException("--add-paint needs --attribute <name>");
                TerrainLayerStacks.AddRow(asset, new TerrainFieldRow { FieldId = f.Id, Kind = TerrainFieldRowKind.Paint, Name = TerrainLayerStacks.DefaultPaintRowName });
                changed.Add($"added a hand-painted row to {f.Name}");
            }
            if (!string.IsNullOrWhiteSpace(edit.AddReference))
            {
                TerrainAttribute f = field ?? throw new InvalidOperationException("--add-reference needs --attribute <name>");
                if (f.Kind == TerrainAttributeKind.Vector2)
                {
                    throw new InvalidOperationException($"{f.Name} is a Vector2 field; reference rows are for Weight / Id fields");
                }
                TerrainFieldSources.Source source = TerrainFieldSources.Find(edit.AddReference)
                    ?? throw new InvalidOperationException($"unknown reference source '{edit.AddReference}' (Slope / Height)");
                var row = new TerrainFieldRow { FieldId = f.Id, Kind = TerrainFieldRowKind.Reference, Source = source.Name, Name = $"参照: {source.Name}" };
                if (source.Name == TerrainFieldSources.Slope)
                {
                    row.InMin = 30.0f;
                    row.InMax = 45.0f;
                }
                else
                {
                    row.InMin = 0.0f;
                    row.InMax = 100.0f;
                }
                ApplyRange(row, edit);
                TerrainLayerStacks.AddRow(asset, row);
                changed.Add($"added a reference row ({source.Name} {row.InMin:0.##}..{row.InMax:0.##} -> {row.OutMin:0.##}..{row.OutMax:0.##}) to {f.Name}");
            }
            if (!string.IsNullOrWhiteSpace(edit.Set))
            {
                TerrainFieldRow row = FindRow(asset, table, field, edit.Set);
                if (edit.Visible is { } v && v != row.Visible) { row.Visible = v; changed.Add($"{Describe(row)}: visible={v}"); }
                if (edit.Locked is { } l && l != row.Locked)
                {
                    if (row.Kind != TerrainFieldRowKind.Paint)
                    {
                        throw new InvalidOperationException("only hand-painted rows can be locked (generated rows are never hand-painted)");
                    }
                    row.Locked = l;
                    changed.Add($"{Describe(row)}: locked={l}");
                }
                if (!string.IsNullOrEmpty(edit.Rename) && edit.Rename != row.Name) { row.Name = edit.Rename; changed.Add($"renamed to {edit.Rename}"); }
                if (edit.InMin != null || edit.InMax != null || edit.OutMin != null || edit.OutMax != null)
                {
                    if (row.Kind != TerrainFieldRowKind.Reference)
                    {
                        throw new InvalidOperationException("--in-min / --in-max / --out-min / --out-max apply to reference rows");
                    }
                    ApplyRange(row, edit);
                    changed.Add($"{Describe(row)}: range {row.InMin:0.##}..{row.InMax:0.##} -> {row.OutMin:0.##}..{row.OutMax:0.##}");
                }
            }
            foreach ((string? key, int direction) in new[] { (edit.MoveUp, +1), (edit.MoveDown, -1) })
            {
                if (string.IsNullOrWhiteSpace(key))
                {
                    continue;
                }
                TerrainFieldRow row = FindRow(asset, table, field, key);
                if (TerrainLayerStacks.MoveRow(asset, row.Id, direction) == null)
                {
                    throw new InvalidOperationException($"{Describe(row)} is already at the {(direction > 0 ? "top" : "bottom")} of its field");
                }
                changed.Add($"moved {Describe(row)} {(direction > 0 ? "up" : "down")}");
            }
            if (!string.IsNullOrWhiteSpace(edit.Remove))
            {
                TerrainFieldRow row = FindRow(asset, table, field, edit.Remove);
                TerrainLayerStacks.RemoveRow(asset, row.Id);
                changed.Add($"removed {Describe(row)}");
            }
            return changed;
        }

        private static void ApplyRange(TerrainFieldRow row, Edit edit)
        {
            if (edit.InMin is { } a) row.InMin = (float)a;
            if (edit.InMax is { } b) row.InMax = (float)b;
            if (edit.OutMin is { } c) row.OutMin = (float)Math.Clamp(c, 0.0, 1.0);
            if (edit.OutMax is { } d) row.OutMax = (float)Math.Clamp(d, 0.0, 1.0);
        }

        private static string Describe(TerrainFieldRow row) =>
            $"row '{(string.IsNullOrEmpty(row.Name) ? TerrainLayerStacks.DefaultName(row) : row.Name)}'";

        private static TerrainAttribute Resolve(TerrainAttributeTable table, string name) =>
            table.Find(name) ?? throw new InvalidOperationException($"attribute \"{name}\" is not in the project's attribute table (terrain.attributes)");

        private static TerrainFieldRow FindRow(TerrainAsset asset, TerrainAttributeTable table, TerrainAttribute? field, string key)
        {
            if (Guid.TryParse(key, out Guid id))
            {
                int index = asset.IndexOfFieldRow(id);
                if (index >= 0)
                {
                    return asset.FieldRows[index];
                }
            }
            TerrainFieldRow? match = null;
            foreach (TerrainFieldRow row in asset.FieldRows)
            {
                if ((field == null || row.FieldId == field.Id)
                    && string.Equals(string.IsNullOrEmpty(row.Name) ? TerrainLayerStacks.DefaultName(row) : row.Name, key, StringComparison.Ordinal))
                {
                    if (match != null)
                    {
                        throw new InvalidOperationException($"more than one row is named '{key}'; use the row id (terrain.field-rows lists them)");
                    }
                    match = row;
                }
            }
            return match ?? throw new InvalidOperationException($"no row '{key}'{(field != null ? " in " + field.Name : string.Empty)} (terrain.field-rows lists the rows)");
        }
    }
}
