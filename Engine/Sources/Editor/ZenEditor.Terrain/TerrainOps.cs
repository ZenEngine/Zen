using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// 地形の操作(op)の本体(Docs/Design/ProceduralLandscape.md §13.12。Operations.md の契約 `terrain.*` から headless(zen.exe)と
    /// エディタの両ハンドラが呼ぶ純ロジック。ファイル I/O・アセットのロード/保存は呼び側)。
    /// - Paint: 名前付き属性(§13.11)へ画像 / 定数を書く(set / add / max / min。矩形限定可)。
    /// - Layers: 編集層の一覧と設定(可視 / ロック / 不透明度 / 単位 / 名前 / 追加 / 削除)。
    /// - Sample: cook 済み product の物理高さと属性値を座標列で読む(AI の自己確認用)。
    /// </summary>
    public static class TerrainOps
    {
        public sealed record PaintResult(int Slot, string Attribute, int Touched, int Width, int Height);

        public sealed record LayerDto(string Id, string Name, string Kind, bool Visible, bool Locked, double HeightAlpha, double HeightUnit,
            double WeightAlpha, int Order);

        public sealed record SampleResult(double X, double Z, double? Height, IReadOnlyDictionary<string, int> Attributes);

        /// <summary>"x0,z0,x1,z1"(テクセル。半開)を読む。null/空 = 全域。</summary>
        public static bool TryParseRect(string? text, out int x0, out int z0, out int x1, out int z1)
        {
            x0 = z0 = x1 = z1 = 0;
            if (string.IsNullOrWhiteSpace(text))
            {
                return true;
            }
            string[] parts = text.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length != 4)
            {
                return false;
            }
            return int.TryParse(parts[0], NumberStyles.Integer, CultureInfo.InvariantCulture, out x0)
                && int.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out z0)
                && int.TryParse(parts[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out x1)
                && int.TryParse(parts[3], NumberStyles.Integer, CultureInfo.InvariantCulture, out z1);
        }

        /// <summary>"x,z;x,z;..."(m)を読む。</summary>
        public static List<(float X, float Z)> ParsePoints(string text)
        {
            var points = new List<(float, float)>();
            foreach (string item in text.Split(';', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
            {
                string[] xz = item.Split(',', StringSplitOptions.TrimEntries);
                if (xz.Length < 2
                    || !float.TryParse(xz[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float x)
                    || !float.TryParse(xz[^1], NumberStyles.Float, CultureInfo.InvariantCulture, out float z))
                {
                    throw new ArgumentException($"point '{item}' is not 'x,z'");
                }
                points.Add((x, z));
            }
            return points;
        }

        /// <summary>
        /// Field の手描きの行へ書く(Docs/Design/TerrainFields.md §3.3。書き込み先 = 一番上の手描きの行・無ければ作る)。
        /// <paramref name="image"/> = 8bit グレースケール(width×height。無ければ <paramref name="value"/> の定数)。画像はソース寸法へ最近傍で
        /// 引き伸ばす(y は上 = z 小。<paramref name="flipY"/> で反転)。
        /// mode = set(目標 = 値・強さ 100% = 下の結果に依らずその値)/ clear(強さ 0 = 手の修正をやめて下の結果に戻す)。
        /// Vector2 は <paramref name="component"/> の面に目標を書く(強さは両成分で共有)。
        /// </summary>
        public static PaintResult Paint(TerrainAsset asset, TerrainAttributeTable table, string attribute, int component,
            byte[]? image, int imageWidth, int imageHeight, float? value, string mode, string? rect, bool flipY)
        {
            int width = asset.SourceWidth, height = asset.SourceHeight;
            if (width <= 0 || height <= 0)
            {
                throw new InvalidOperationException("the terrain has no heightmap (import one first: terrain.import-heightmap)");
            }
            TerrainAttribute? field = table.Find(attribute);
            if (field == null || !field.IsValid || !table.TryResolveSlot(attribute, component, out int slot))
            {
                throw new InvalidOperationException($"attribute \"{attribute}\" is not in the project's attribute table (terrain.attributes)");
            }
            TerrainBrushBlockReason blocked = TerrainLayerStacks.PaintBlockReason(asset, field.Id);
            if (blocked != TerrainBrushBlockReason.None)
            {
                throw new InvalidOperationException($"the hand-painted row of \"{attribute}\" is {(blocked == TerrainBrushBlockReason.Locked ? "locked" : "hidden")} (unlock / show it in the Terrain panel first)");
            }
            string m = (mode ?? "set").Trim().ToLowerInvariant();
            if (m is not ("set" or "clear"))
            {
                throw new InvalidOperationException($"unknown mode '{mode}' (set = overwrite with the value / clear = go back to the result below)");
            }
            if (m == "set" && image == null && value == null)
            {
                throw new InvalidOperationException("give --image <png> or --value <0..1>");
            }
            if (image != null && (imageWidth <= 0 || imageHeight <= 0 || image.Length < imageWidth * imageHeight))
            {
                throw new InvalidOperationException("the image is empty or not 8-bit grayscale");
            }
            if (!TryParseRect(rect, out int x0, out int z0, out int x1, out int z1))
            {
                throw new InvalidOperationException("--rect expects 'x0,z0,x1,z1' (texels, half-open)");
            }
            if (string.IsNullOrEmpty(rect))
            {
                x0 = 0; z0 = 0; x1 = width; z1 = height;
            }
            x0 = Math.Clamp(x0, 0, width); x1 = Math.Clamp(x1, 0, width);
            z0 = Math.Clamp(z0, 0, height); z1 = Math.Clamp(z1, 0, height);
            int texels = width * height;
            int components = field.SlotCount;
            int plane = (slot - field.Slot) * texels;
            int index = TerrainLayerStacks.EnsurePaintRow(asset, field.Id, out _);
            (AssetBulkData? targetBulk, AssetBulkData? strengthBulk) = asset.FieldRowBulks(index);
            byte[] target = targetBulk?.Load() is { } t && t.Length == texels * components ? (byte[])t.Clone() : new byte[texels * components];
            byte[] strength = strengthBulk?.Load() is { } st && st.Length == texels ? (byte[])st.Clone() : new byte[texels];
            int constant = value != null ? (int)MathF.Round(Math.Clamp(value.Value, 0.0f, 1.0f) * 255.0f) : 0;
            int touched = 0;
            for (int z = z0; z < z1; z++)
            {
                for (int x = x0; x < x1; x++)
                {
                    int i = z * width + x;
                    if (m == "clear")
                    {
                        if (strength[i] != 0)
                        {
                            strength[i] = 0;
                            touched++;
                        }
                        continue;
                    }
                    int src = constant;
                    if (image != null)
                    {
                        int ix = Math.Min(imageWidth - 1, (int)((long)x * imageWidth / Math.Max(1, width)));
                        int iz = Math.Min(imageHeight - 1, (int)((long)z * imageHeight / Math.Max(1, height)));
                        if (flipY) iz = imageHeight - 1 - iz;
                        src = image[iz * imageWidth + ix];
                        if (value != null)
                        {
                            src = (int)MathF.Round(src * Math.Clamp(value.Value, 0.0f, 1.0f)); // 画像 × 定数(倍率)
                        }
                    }
                    if (target[plane + i] != src || strength[i] != 255)
                    {
                        if (strength[i] == 0 && components > 1)
                        {
                            // 強さは成分で共有 = 初めて描くテクセルの他の成分は既定値から(書かない成分を 0 に固定しない)。
                            for (int c = 0; c < components; c++)
                            {
                                target[c * texels + i] = (byte)Math.Clamp(field.Default, 0, 255);
                            }
                        }
                        target[plane + i] = (byte)src;
                        strength[i] = 255;
                        touched++;
                    }
                }
            }
            asset.SetFieldRowBulks(index, new AssetBulkData(target), new AssetBulkData(strength));
            return new PaintResult(slot, attribute, touched, width, height);
        }

        public static List<LayerDto> ListLayers(TerrainAsset asset)
        {
            var list = new List<LayerDto>();
            for (int i = 0; i < asset.EditLayers.Count; i++)
            {
                TerrainEditLayer l = asset.EditLayers[i];
                list.Add(new LayerDto(l.Id.ToString(), l.Name, l.Kind.ToString(), l.Visible, l.Locked, l.HeightAlpha, l.HeightUnit, l.WeightAlpha, i));
            }
            return list;
        }

        public static TerrainEditLayer? FindLayer(TerrainAsset asset, string nameOrId)
        {
            foreach (TerrainEditLayer l in asset.EditLayers)
            {
                if (string.Equals(l.Name, nameOrId, StringComparison.Ordinal) || string.Equals(l.Id.ToString(), nameOrId, StringComparison.OrdinalIgnoreCase))
                {
                    return l;
                }
            }
            return null;
        }

        /// <summary>層の設定を書く。戻り値 = 変えた項目名。無い層は例外。</summary>
        public static List<string> EditLayer(TerrainAsset asset, string nameOrId, bool? visible, bool? locked, double? heightAlpha,
            double? heightUnit, double? weightAlpha, string? rename)
        {
            TerrainEditLayer layer = FindLayer(asset, nameOrId)
                ?? throw new InvalidOperationException($"layer \"{nameOrId}\" not found (terrain.layers lists names and ids)");
            var changed = new List<string>();
            if (visible != null && layer.Visible != visible.Value) { layer.Visible = visible.Value; changed.Add("Visible"); }
            if (locked != null && layer.Locked != locked.Value) { layer.Locked = locked.Value; changed.Add("Locked"); }
            if (heightAlpha != null) { layer.HeightAlpha = (float)Math.Clamp(heightAlpha.Value, -1.0, 1.0); changed.Add("HeightAlpha"); }
            if (heightUnit != null && heightUnit.Value > 0.0) { layer.HeightUnit = (float)heightUnit.Value; changed.Add("HeightUnit"); }
            if (weightAlpha != null) { layer.WeightAlpha = (float)Math.Clamp(weightAlpha.Value, 0.0, 1.0); changed.Add("WeightAlpha"); }
            if (!string.IsNullOrWhiteSpace(rename) && rename != layer.Name) { layer.Name = rename; changed.Add("Name"); }
            return changed;
        }

        /// <summary>層の一括編集(op の引数そのまま)。戻り値 = 変えた項目。無い層・不正は InvalidOperationException。</summary>
        public static List<string> EditLayers(TerrainAsset asset, string? addPaint, string? set, bool? visible, bool? locked, double? alpha,
            double? unit, double? weightAlpha, string? rename, string? remove)
        {
            var changed = new List<string>();
            if (!string.IsNullOrWhiteSpace(addPaint))
            {
                if (asset.AddPaintLayer(addPaint) == null)
                {
                    throw new InvalidOperationException("could not add a paint layer (layer budget?)");
                }
                changed.Add("AddPaint:" + addPaint);
            }
            if (!string.IsNullOrWhiteSpace(set))
            {
                foreach (string f in EditLayer(asset, set, visible, locked, alpha, unit, weightAlpha, rename))
                {
                    changed.Add(set + "." + f);
                }
            }
            if (!string.IsNullOrWhiteSpace(remove))
            {
                TerrainEditLayer layer = FindLayer(asset, remove) ?? throw new InvalidOperationException($"layer \"{remove}\" not found");
                asset.RemoveEditLayer(asset.EditLayers.IndexOf(layer));
                changed.Add("Remove:" + remove);
            }
            return changed;
        }

        /// <summary>
        /// 属性表の編集(set = 表全体の JSON / add + kind + slot + default / remove)。戻り値 = 変えたか。表は検証済み(不正は例外)。
        /// </summary>
        public static bool EditAttributes(string? set, string? add, string? kind, int? slot, int? defaultValue, string? remove, out TerrainAttributeTable table)
        {
            table = TerrainAttributes.Current.Clone();
            bool changed = false;
            if (!string.IsNullOrWhiteSpace(set))
            {
                table = TerrainAttributes.Deserialize(set)
                    ?? throw new InvalidOperationException("--set is not valid JSON for the attribute table (example: {\"Attributes\":[{\"Name\":\"Density\",\"Kind\":\"Weight\",\"Slot\":0}]})");
                changed = true;
            }
            if (!string.IsNullOrWhiteSpace(add))
            {
                TerrainAttribute? existing = table.Find(add);
                if (existing == null)
                {
                    existing = new TerrainAttribute { Name = add };
                    table.Attributes.Add(existing);
                }
                if (!string.IsNullOrWhiteSpace(kind))
                {
                    if (!Enum.TryParse(kind, ignoreCase: true, out TerrainAttributeKind parsed))
                    {
                        throw new InvalidOperationException($"unknown kind '{kind}' (Weight / Id / Vector2)");
                    }
                    existing.Kind = parsed;
                }
                if (slot != null) existing.Slot = slot.Value;
                if (defaultValue != null) existing.Default = defaultValue.Value;
                changed = true;
            }
            if (!string.IsNullOrWhiteSpace(remove))
            {
                if (table.Attributes.RemoveAll(a => string.Equals(a.Name, remove, StringComparison.Ordinal)) == 0)
                {
                    throw new InvalidOperationException($"attribute \"{remove}\" not found");
                }
                changed = true;
            }
            if (changed)
            {
                List<string> errors = table.Validate();
                if (errors.Count > 0)
                {
                    throw new InvalidOperationException("attribute table invalid: " + string.Join("; ", errors) + " (slots are 0..3, Vector2 takes two consecutive slots, names must be unique)");
                }
            }
            return changed;
        }

        /// <summary>
        /// プロジェクトのバイオーム表(§5.1)を編集する。set = 表全体の JSON / add = 名前で追加・更新(id / color / description)/
        /// remove = 削除 / attribute = 格納する Id 属性(空文字 = 専用 BiomeId 層)。変更があれば属性表に対して検証する(保存は呼び側)。
        /// </summary>
        public static bool EditBiomes(string? set, string? add, int? id, string? color, string? description, string? remove, string? attribute,
            out TerrainBiomeTable table)
        {
            table = TerrainBiomes.Current.Clone();
            bool changed = false;
            if (!string.IsNullOrWhiteSpace(set))
            {
                try
                {
                    table = System.Text.Json.JsonSerializer.Deserialize<TerrainBiomeTable>(set)
                        ?? throw new InvalidOperationException("--set is empty");
                }
                catch (System.Text.Json.JsonException e)
                {
                    throw new InvalidOperationException("--set is not valid JSON for the biome table (example: {\"Attribute\":\"Ecotope\",\"Biomes\":[{\"Name\":\"Forest\",\"Id\":1}]}): " + e.Message);
                }
                changed = true;
            }
            if (attribute != null)
            {
                table.Attribute = attribute.Trim();
                changed = true;
            }
            if (!string.IsNullOrWhiteSpace(add))
            {
                BiomeDefinition? existing = table.Find(add);
                if (existing == null)
                {
                    existing = new BiomeDefinition { Name = add, Id = NextFreeBiomeId(table) };
                    table.Biomes.Add(existing);
                }
                if (id != null) existing.Id = id.Value;
                if (color != null) existing.Color = color;
                if (description != null) existing.Description = description;
                changed = true;
            }
            if (!string.IsNullOrWhiteSpace(remove))
            {
                if (table.Biomes.RemoveAll(b => string.Equals(b.Name, remove, StringComparison.Ordinal)) == 0)
                {
                    throw new InvalidOperationException($"biome \"{remove}\" not found");
                }
                changed = true;
            }
            if (changed)
            {
                List<string> errors = table.Validate(TerrainAttributes.Current);
                if (errors.Count > 0)
                {
                    throw new InvalidOperationException("biome table invalid: " + string.Join("; ", errors)
                        + " (ids are 1..254 and unique; the storage attribute must be an Id attribute in terrain.attributes)");
                }
            }
            return changed;
        }

        private static int NextFreeBiomeId(TerrainBiomeTable table)
        {
            for (int candidate = TerrainBiomeTable.MinId; candidate <= TerrainBiomeTable.MaxId; candidate++)
            {
                if (table.FindById(candidate) == null)
                {
                    return candidate;
                }
            }
            return TerrainBiomeTable.MaxId;
        }

        /// <summary>
        /// 「このバイオームを塗る」= (格納する属性名, 値 0..1)。塗りの op / ボリュームがバイオーム名で書けるように。
        /// 格納が専用 BiomeId 層(属性なし)の場合は塗る道具が無いので例外(表の格納属性を Id 属性にする案内)。
        /// </summary>
        public static (string Attribute, double Value) BiomePaintTarget(string biomeName)
        {
            TerrainBiomeTable table = TerrainBiomes.Current;
            BiomeDefinition biome = table.Find(biomeName)
                ?? throw new InvalidOperationException($"biome \"{biomeName}\" is not in the project's biome table (terrain.biomes)");
            if (string.IsNullOrWhiteSpace(table.Attribute))
            {
                throw new InvalidOperationException("the biome table has no storage attribute; set one with terrain.biomes --attribute <Id attribute> (the dedicated BiomeId layer has no paint tools)");
            }
            return (table.Attribute, biome.Id / 255.0);
        }

        /// <summary>
        /// 塗り op の値の解決: <paramref name="biome"/> が指定されれば、その ID を値にする(属性は表の格納属性と一致していなければ例外)。
        /// 無指定ならそのまま。
        /// </summary>
        public static double? ResolvePaintValue(string attribute, double? value, string? biome)
        {
            if (string.IsNullOrWhiteSpace(biome))
            {
                return value;
            }
            (string storage, double id) = BiomePaintTarget(biome);
            if (!string.Equals(storage, attribute, StringComparison.Ordinal))
            {
                throw new InvalidOperationException($"--biome paints the biome table's storage attribute \"{storage}\", not \"{attribute}\"");
            }
            return id;
        }

        /// <summary>
        /// cook 済み product(物理 chunk = 末尾 bulk)の高さと、Field の**評価結果**(cook と同じ値 = 手描き・参照・ボリュームを合成した後)を
        /// 座標列(ワールド m)で読む。<paramref name="sourcePath"/> = アセットの .znasset(Field の評価に使う)。
        /// translation = 地形 Entity の平行移動。範囲外は Height null。
        /// </summary>
        public static List<SampleResult> Sample(TerrainAsset asset, TerrainAttributeTable table, string sourcePath, string cookedPath,
            IReadOnlyList<(float X, float Z)> points, float tx, float ty, float tz)
        {
            string? plan = TerrainFieldPlan.WriteSideInput(sourcePath, table);
            int width = asset.SourceWidth, height = asset.SourceHeight;
            const float spacing = TerrainSplineSync.SampleSpacingMeters;
            int sectorsX = asset.SectorsX > 0 ? asset.SectorsX : TerrainPaintBrush.SectorsFor(width);
            float[]? physics = null;
            if (File.Exists(cookedPath) && AssetFile.TryReadHeader(cookedPath, out AssetFileHeader header) && header.BulkChunks.Count > 0)
            {
                byte[] bytes = AssetFile.ReadBulkChunk(cookedPath, header.BulkChunks[header.BulkChunks.Count - 1]);
                physics = new float[bytes.Length / 4];
                Buffer.BlockCopy(bytes, 0, physics, 0, physics.Length * 4);
            }
            var fields = new Dictionary<int, byte[]>();
            var results = new List<SampleResult>();
            foreach ((float X, float Z) p in points)
            {
                float fx = (p.X - tx - asset.OriginX) / spacing;
                float fz = (p.Z - tz - asset.OriginZ) / spacing;
                double? y = null;
                if (physics != null && fx >= 0 && fz >= 0 && fx <= width - 1 && fz <= height - 1)
                {
                    const int quads = TerrainPaintBrush.SectorQuads;
                    const int n = TerrainPaintBrush.SectorSamples;
                    int sx = Math.Min((int)(fx / quads), sectorsX - 1);
                    int sz = (int)(fz / quads);
                    int ordinal = sz * sectorsX + sx;
                    if ((ordinal + 1) * n * n <= physics.Length)
                    {
                        float lx = fx - sx * quads, lz = fz - sz * quads;
                        int i0 = Math.Min((int)lx, n - 2), j0 = Math.Min((int)lz, n - 2);
                        float u = Math.Clamp(lx - i0, 0.0f, 1.0f), v = Math.Clamp(lz - j0, 0.0f, 1.0f);
                        int b = ordinal * n * n;
                        float h00 = physics[b + j0 * n + i0], h10 = physics[b + j0 * n + i0 + 1];
                        float h01 = physics[b + (j0 + 1) * n + i0], h11 = physics[b + (j0 + 1) * n + i0 + 1];
                        if (h00 < float.MaxValue / 2 && h10 < float.MaxValue / 2 && h01 < float.MaxValue / 2 && h11 < float.MaxValue / 2)
                        {
                            float hy = (h00 * (1 - u) + h10 * u) * (1 - v) + (h01 * (1 - u) + h11 * u) * v;
                            y = hy + ty;
                        }
                    }
                }
                var attributes = new Dictionary<string, int>(StringComparer.Ordinal);
                if (fx >= 0 && fz >= 0 && fx <= width - 1 && fz <= height - 1)
                {
                    int ix = (int)MathF.Round(fx), iz = (int)MathF.Round(fz);
                    foreach (TerrainAttribute a in TerrainAttributeChoices.Choices(table))
                    {
                        for (int c = 0; c < a.SlotCount; c++)
                        {
                            if (!fields.TryGetValue(a.Slot, out byte[]? field))
                            {
                                field = plan != null ? TerrainLiveDiff.EvaluateField(sourcePath, plan, a.Slot, -1, new List<string>()) ?? Array.Empty<byte>() : Array.Empty<byte>();
                                fields[a.Slot] = field;
                            }
                            int texel = c * width * height + iz * width + ix;
                            int val = field.Length == width * height * a.SlotCount ? field[texel] : a.Default; // 計画に無い Field = 既定値
                            attributes[a.Kind == TerrainAttributeKind.Vector2 ? a.Name + (c == 0 ? ".x" : ".y") : a.Name] = val;
                        }
                    }
                }
                results.Add(new SampleResult(p.X, p.Z, y, attributes));
            }
            return results;
        }
    }

    /// <summary>in-proc の地形 cook(Zen-TerrainCookHost.dll の ZenCookTerrain。op の自己確認用)。</summary>
    public static class TerrainCookInProcess
    {
        public static bool IsAvailable(out string? error) => NativeTerrainCook.IsAvailable(out error);

        /// <summary>戻り値 = 終了コード(0 成功)。</summary>
        public static int Cook(string inPath, string outPath, List<string> log) => NativeTerrainCook.Cook(inPath, outPath, log);
    }
}
