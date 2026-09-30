using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Terrain
{
    /// <summary>WorldData ペイントのスタンプ 1 個(ワールド XZ + 筆圧)。ランタイムの TerrainBrushStampsMsg と 1:1。</summary>
    public readonly record struct TerrainPaintStamp(float X, float Z, float Pressure);

    /// <summary>フォールオフ(§13.13。C++ TerrainBrushFalloff と同じ値)。s = 正規化した距離(0 = 内周、1 = 外周)。</summary>
    public enum TerrainBrushFalloff
    {
        /// <summary>1 − smoothstep(s²)(既定)。</summary>
        Smooth = 0,
        /// <summary>1 − s。</summary>
        Linear = 1,
        /// <summary>√(1 − s²)(丸い山)。</summary>
        Spherical = 2,
        /// <summary>1 − √(1 − (1 − s)²)(尖り)。</summary>
        Tip = 3,
    }

    /// <summary>ブラシの形(§13.13。C++ TerrainBrushShape と同じ値)。</summary>
    public enum TerrainBrushShape
    {
        Circle = 0,
        /// <summary>円の重みにマスク画像を掛ける(中心 = スタンプ、辺 = 直径)。</summary>
        Alpha = 1,
        /// <summary>マスク画像をワールド XZ に PatternScale 周期で敷き詰めて掛ける。</summary>
        Pattern = 2,
    }

    /// <summary>ブラシのマスク画像(u8 グレースケール、行優先)。</summary>
    public sealed record TerrainBrushMaskImage(byte[] Data, int Width, int Height)
    {
        /// <summary>マスクの一辺の上限(ブラシのスタンプに要る解像度。大きい画像は縮めて持つ)。</summary>
        public const int MaxSide = 256;

        public bool IsValid => Data != null && Width > 0 && Height > 0 && Data.Length >= Width * Height;

        /// <summary>
        /// テクスチャアセットのソース画素からマスクを作る(R チャンネル = 白が効く。一辺は <see cref="MaxSide"/> まで縮める)。
        /// 作れなければ null と理由(<paramref name="status"/>)。成功時の status = 表示用の寸法。
        /// </summary>
        public static TerrainBrushMaskImage? FromTexture(Texture2DAsset texture, out string status)
        {
            if (texture.SourceData is not { Width: > 0, Height: > 0, Pixels: { } pixels } source)
            {
                status = "テクスチャにソース画素がありません";
                return null;
            }
            byte[] raw = pixels.Load();
            if (raw.Length < (long)source.Width * source.Height * ZenEditor.Image.TextureSourceFormatInfo.BytesPerPixel(source.Format))
            {
                status = "テクスチャのソース画素が壊れています";
                return null;
            }
            // 値のまま(表示用の sRGB 変換を通さない = float の 0.5 は 128)。
            byte[] red = ZenEditor.Image.ImageConvert.RedToUnorm8(raw, source.Width, source.Height, source.Format);
            int w = System.Math.Min(source.Width, MaxSide), h = System.Math.Min(source.Height, MaxSide);
            var gray = new byte[w * h];
            for (int y = 0; y < h; y++)
            {
                int sy = (int)((long)y * source.Height / h);
                for (int x = 0; x < w; x++)
                {
                    int sx = (int)((long)x * source.Width / w);
                    gray[y * w + x] = red[sy * source.Width + sx];
                }
            }
            status = $"マスク {source.Width}x{source.Height}" + (w != source.Width || h != source.Height ? $" → {w}x{h}" : string.Empty);
            return new TerrainBrushMaskImage(gray, w, h);
        }
    }

    /// <summary>
    /// Field の手描きのブラシ値(押した時点の値。ストローク中は変えない)。Kind = Field の型(§13.11)。
    /// 塗る = Value へ上書き(Subtract = 0 へ上書き = 消す)。Id = 硬い縁(重み × 筆圧 ≥ 0.5)。Vector2 = ストロークの向き(128 中心)。
    /// §13.13: Falloff / Shape + Mask(+ MaskRotation ラジアン・PatternScale m)は重みに掛かる。Buildup(0..1、0 = 無制限)= 強さをストローク開始 + Buildup に収める。
    /// </summary>
    public sealed record TerrainPaintBrushParams(float Radius, float Hardness, float Strength, bool Subtract,
        TerrainAttributeKind Kind = TerrainAttributeKind.Weight, int Value = 255,
        TerrainBrushFalloff Falloff = TerrainBrushFalloff.Smooth, float Buildup = 0.0f,
        TerrainBrushShape Shape = TerrainBrushShape.Circle, TerrainBrushMaskImage? Mask = null, float MaskRotation = 0.0f, float PatternScale = 16.0f);

    /// <summary>
    /// WorldData ペイント層(u8・地形ソースと同寸)へのブラシ適用と、GPU 常駐ノード(257²・LOD 段)への写し(ProceduralLandscape.md §13.5)。
    /// 正本はエディタの bulk(cook がそのまま product へ積む)= GPU は表示。重み w(d²) は高さブラシ(TerrainCook/BrushApply.h)と同じ式:
    /// d² ≤ (r·h)² は 1、d² ≥ r² は 0、その間は 1 − smoothstep。値 v' = clamp(v ± strength × 255 × w × pressure, 0, 255)を
    /// スタンプごとに逐次(float で持って最後に丸める = 同じストロークの重なりが飽和しない)。
    /// </summary>
    public static class TerrainPaintBrush
    {
        public const int SectorQuads = 256;
        public const int SectorSamples = 257;
        public const float SampleSpacing = 0.5f;

        /// <summary>高さブラシと同じ重み(距離の二乗から)。Smooth。</summary>
        public static float Weight(float distanceSq, float radius, float hardness) => Weight(distanceSq, radius, hardness, TerrainBrushFalloff.Smooth);

        /// <summary>高さブラシ(BrushApply.h TerrainBrushWeightSq)と同じ重み。フォールオフは §13.13。</summary>
        public static float Weight(float distanceSq, float radius, float hardness, TerrainBrushFalloff falloff)
        {
            if (radius <= 0.0f)
            {
                return 0.0f;
            }
            float r2 = radius * radius;
            if (distanceSq >= r2)
            {
                return 0.0f;
            }
            float inner = radius * Math.Clamp(hardness, 0.0f, 0.999f);
            float i2 = inner * inner;
            if (distanceSq <= i2)
            {
                return 1.0f;
            }
            float t = (distanceSq - i2) / (r2 - i2);
            switch (falloff)
            {
                case TerrainBrushFalloff.Linear:
                    return 1.0f - MathF.Sqrt(t);
                case TerrainBrushFalloff.Spherical:
                    return MathF.Sqrt(1.0f - t);
                case TerrainBrushFalloff.Tip:
                {
                    float q = 1.0f - MathF.Sqrt(t);
                    return 1.0f - MathF.Sqrt(1.0f - q * q);
                }
                default:
                    return 1.0f - (t * t * (3.0f - 2.0f * t));
            }
        }

        /// <summary>マスクの手動バイリニア(C++ TerrainBrushMaskSample と同じ手順)。u, v ∈ [0,1]。</summary>
        public static float MaskSample(TerrainBrushMaskImage mask, float u, float v)
        {
            if (!mask.IsValid)
            {
                return 1.0f;
            }
            float fx = Math.Clamp(u, 0.0f, 1.0f) * (mask.Width - 1);
            float fy = Math.Clamp(v, 0.0f, 1.0f) * (mask.Height - 1);
            int x0 = (int)fx, y0 = (int)fy;
            int x1 = Math.Min(x0 + 1, mask.Width - 1), y1 = Math.Min(y0 + 1, mask.Height - 1);
            float tx = fx - x0, ty = fy - y0;
            float a = mask.Data[y0 * mask.Width + x0] * (1.0f / 255.0f);
            float b = mask.Data[y0 * mask.Width + x1] * (1.0f / 255.0f);
            float c = mask.Data[y1 * mask.Width + x0] * (1.0f / 255.0f);
            float d = mask.Data[y1 * mask.Width + x1] * (1.0f / 255.0f);
            float top = a + (b - a) * tx;
            float bottom = c + (d - c) * tx;
            return top + (bottom - top) * ty;
        }

        /// <summary>
        /// 形の重み(C++ TerrainBrushMaskWeight)。dx/dz = テクセル − スタンプ(m)、x/z = テクセルのワールド XZ。Circle またはマスク無し = 1。
        /// Alpha: 回転した (dx, dz) / (2r) + 0.5(外は 0)。Pattern: 回転したワールド XZ / PatternScale の小数部。
        /// </summary>
        public static float MaskWeight(TerrainPaintBrushParams brush, float dx, float dz, float x, float z)
        {
            if (brush.Shape == TerrainBrushShape.Circle || brush.Mask == null || !brush.Mask.IsValid)
            {
                return 1.0f;
            }
            float c = MathF.Cos(brush.MaskRotation), s = MathF.Sin(brush.MaskRotation);
            if (brush.Shape == TerrainBrushShape.Alpha)
            {
                if (brush.Radius <= 0.0f)
                {
                    return 0.0f;
                }
                float lx = dx * c + dz * s, lz = dz * c - dx * s;
                float u = lx / (2.0f * brush.Radius) + 0.5f, v = lz / (2.0f * brush.Radius) + 0.5f;
                if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
                {
                    return 0.0f;
                }
                return MaskSample(brush.Mask, u, v);
            }
            float inv = brush.PatternScale > 0.0f ? 1.0f / brush.PatternScale : 0.0f;
            float px = (x * c + z * s) * inv, pz = (z * c - x * s) * inv;
            return MaskSample(brush.Mask, px - MathF.Floor(px), pz - MathF.Floor(pz));
        }

        private static float StampWeight(TerrainPaintBrushParams brush, float dx, float dz, float x, float z)
        {
            float w = Weight(dx * dx + dz * dz, brush.Radius, brush.Hardness, brush.Falloff);
            if (w > 0.0f && brush.Shape != TerrainBrushShape.Circle)
            {
                w *= MaskWeight(brush, dx, dz, x, z);
            }
            return w;
        }

        /// <summary>
        /// Field の手描きの行へのストローク(Docs/Design/TerrainFields.md §3.3)。行は 目標 T(成分ごとの面)+ 強さ S を持ち、
        /// 評価は 結果 = 下 × (1 − S) + T × S。スタンプ 1 回 = 強さ k = strength × 重み × 筆圧 の上書きを行の上へ重ねる
        /// (プリマルチプライドの over 合成 = 下の値に依らず 1 組の (T, S) に畳める):
        ///   塗る(値 v): S2 = S + (1 − S)·k、T2 = (T·S·(1 − k) + v·k) / S2
        ///   修正を消す: S2 = S·(1 − k)(T はそのまま = 下の結果が戻る)
        /// 「岩を消す」= 値 0 で塗る(下が変わっても 0 のまま)。Id = 重み × 筆圧 ≥ 0.5 で (v, 255) / 修正を消す = S 0。
        /// Vector2 = ストロークの向き(128 + 127 × 単位ベクトル)を値として成分ごとに同じ式(向きが取れないスタンプは塗らない)。
        /// 蓄積上限 Buildup(0..1、0 = 無制限)= 強さを ストローク開始の強さ + Buildup に収める(塗る側のみ)。
        /// 戻り値 = 触ったセクタ(sz × sectorsX + sx。境界サンプルを共有する隣も含む)。
        /// </summary>
        public static HashSet<int> ApplyToPaintRow(byte[] target, byte[] strength, int components, int width, int height,
            float originX, float originZ, float spacing, TerrainPaintBrushParams brush, bool restore,
            IReadOnlyList<TerrainPaintStamp> stamps, byte[]? strokeStartStrength, ref TerrainPaintStamp? previous)
        {
            var touched = new HashSet<int>();
            int texels = width * height;
            if (texels <= 0 || strength.Length != texels || target.Length != texels * components || brush.Radius <= 0.0f)
            {
                return touched;
            }
            int sectorsX = Math.Max(1, (width - 1 + SectorQuads - 1) / SectorQuads);
            float strengthScale = Math.Clamp(brush.Strength, 0.0f, 1.0f);
            bool idKind = brush.Kind == TerrainAttributeKind.Id;
            bool vectorKind = brush.Kind == TerrainAttributeKind.Vector2 && components == 2;
            float value = brush.Subtract ? 0.0f : Math.Clamp(brush.Value, 0, 255) / 255.0f;
            bool limit = brush.Buildup > 0.0f && !idKind && !restore;
            byte[]? start = strokeStartStrength != null && strokeStartStrength.Length == texels ? strokeStartStrength : null;
            Span<float> values = stackalloc float[2];
            foreach (TerrainPaintStamp stamp in stamps)
            {
                values[0] = value;
                values[1] = value;
                if (vectorKind)
                {
                    float dirX = 0.0f, dirZ = 0.0f;
                    bool haveDirection = false;
                    if (previous is { } prev)
                    {
                        dirX = stamp.X - prev.X;
                        dirZ = stamp.Z - prev.Z;
                        float len = MathF.Sqrt(dirX * dirX + dirZ * dirZ);
                        // 向きは半径の 1/4 以上動いたスタンプ間で取る(地表の当たりの揺れで向きが暴れないように)。
                        if (len >= MathF.Max(1.0e-4f, brush.Radius * 0.25f))
                        {
                            dirX /= len;
                            dirZ /= len;
                            haveDirection = true;
                        }
                    }
                    if (haveDirection || previous == null)
                    {
                        previous = stamp;
                    }
                    if (!haveDirection && !brush.Subtract && !restore)
                    {
                        continue;
                    }
                    values[0] = brush.Subtract ? 128.0f / 255.0f : (128.0f + 127.0f * dirX) / 255.0f;
                    values[1] = brush.Subtract ? 128.0f / 255.0f : (128.0f + 127.0f * dirZ) / 255.0f;
                }
                float cx = (stamp.X - originX) / spacing;
                float cz = (stamp.Z - originZ) / spacing;
                float rTex = brush.Radius / spacing;
                int x0 = Math.Max(0, (int)MathF.Floor(cx - rTex)), x1 = Math.Min(width - 1, (int)MathF.Ceiling(cx + rTex));
                int z0 = Math.Max(0, (int)MathF.Floor(cz - rTex)), z1 = Math.Min(height - 1, (int)MathF.Ceiling(cz + rTex));
                if (x0 > x1 || z0 > z1)
                {
                    continue;
                }
                float pressure = Math.Clamp(stamp.Pressure, 0.0f, 1.0f);
                for (int z = z0; z <= z1; z++)
                {
                    float dz = (z - cz) * spacing;
                    float wz = originZ + z * spacing;
                    for (int x = x0; x <= x1; x++)
                    {
                        float dx = (x - cx) * spacing;
                        float w = StampWeight(brush, dx, dz, originX + x * spacing, wz);
                        if (w <= 0.0f)
                        {
                            continue;
                        }
                        int i = z * width + x;
                        if (idKind)
                        {
                            // カテゴリ ID は混ざらない: 重み × 筆圧が 0.5 以上のテクセルだけ、置く(強さ 255)/ 修正を消す(強さ 0)。
                            if (w * pressure >= 0.5f)
                            {
                                if (restore)
                                {
                                    strength[i] = 0;
                                }
                                else
                                {
                                    target[i] = (byte)Math.Clamp(brush.Subtract ? 0 : brush.Value, 0, 255);
                                    strength[i] = 255;
                                }
                            }
                            continue;
                        }
                        float k = strengthScale * w * pressure;
                        float s = strength[i] / 255.0f;
                        if (restore)
                        {
                            strength[i] = (byte)Math.Clamp((int)MathF.Round(s * (1.0f - k) * 255.0f), 0, 255);
                            continue;
                        }
                        float s2 = s + (1.0f - s) * k;
                        if (limit)
                        {
                            float s0 = (start != null ? start[i] : strength[i]) / 255.0f;
                            s2 = MathF.Min(s2, MathF.Min(1.0f, s0 + brush.Buildup));
                            k = s2 >= 1.0f ? 1.0f : (s2 - s) / MathF.Max(1.0e-6f, 1.0f - s); // 収めた強さに合う k
                            if (k <= 0.0f)
                            {
                                continue;
                            }
                        }
                        for (int c = 0; c < components; c++)
                        {
                            float t = target[c * texels + i] / 255.0f;
                            float v = vectorKind ? values[c] : value;
                            float t2 = s2 > 0.0f ? (t * s * (1.0f - k) + v * k) / s2 : v;
                            target[c * texels + i] = (byte)Math.Clamp((int)MathF.Round(t2 * 255.0f), 0, 255);
                        }
                        strength[i] = (byte)Math.Clamp((int)MathF.Round(s2 * 255.0f), 0, 255);
                    }
                }
                int sx0 = x0 / SectorQuads, sx1 = x1 / SectorQuads, sz0 = z0 / SectorQuads, sz1 = z1 / SectorQuads;
                if (x0 % SectorQuads == 0 && x0 > 0) sx0--;
                if (z0 % SectorQuads == 0 && z0 > 0) sz0--;
                for (int sz = sz0; sz <= sz1; sz++)
                {
                    for (int sx = sx0; sx <= sx1; sx++)
                    {
                        touched.Add(sz * sectorsX + sx);
                    }
                }
            }
            return touched;
        }

        /// <summary>
        /// 表示用の結果 = 下 × (1 − S) + T × S(C++ FieldStack.h ComposeTerrainFieldOverwrite と同じ整数式。Id は S ≥ 128 で置換)。
        /// below / target / result = 成分ごとの面(texels × components)。
        /// </summary>
        public static void ComposePaintRow(byte[] below, byte[] target, byte[] strength, int components, bool idKind, byte[] result)
        {
            int texels = strength.Length;
            for (int c = 0; c < components; c++)
            {
                int o = c * texels;
                for (int i = 0; i < texels; i++)
                {
                    int s = strength[i];
                    result[o + i] = idKind
                        ? (s >= 128 ? target[o + i] : below[o + i])
                        : (byte)((below[o + i] * (255 - s) + target[o + i] * s + 127) / 255);
                }
            }
        }

        /// <summary>
        /// ノード(lod, gridX, gridZ)の 257² を場から切り出す(cook と同じ規則: LOD0 = スライス、LOD l = 2^l:1 の最近傍間引き
        /// = 親 (i, j) は場の (gridX·256·2^l + i·2^l, …)。場の外 = 0)。
        /// </summary>
        public static byte[] BuildNodeTexture(byte[] field, int width, int height, int lod, int gridX, int gridZ)
        {
            var node = new byte[SectorSamples * SectorSamples];
            int step = 1 << lod;
            int baseX = gridX * SectorQuads * step, baseZ = gridZ * SectorQuads * step;
            for (int j = 0; j < SectorSamples; j++)
            {
                int z = baseZ + j * step;
                if (z < 0 || z >= height)
                {
                    continue;
                }
                int row = z * width;
                for (int i = 0; i < SectorSamples; i++)
                {
                    int x = baseX + i * step;
                    if (x >= 0 && x < width)
                    {
                        node[j * SectorSamples + i] = field[row + x];
                    }
                }
            }
            return node;
        }

        /// <summary>触ったセクタ群が属するノード(LOD0 のセクタ + 各段の祖先)の (lod, gridX, gridZ)。重複なし。</summary>
        public static List<(int Lod, int GridX, int GridZ)> AffectedNodes(IEnumerable<int> touchedSectors, int sectorsX, int lodCount)
        {
            var result = new List<(int, int, int)>();
            var seen = new HashSet<(int, int, int)>();
            foreach (int s in touchedSectors)
            {
                int sx = s % sectorsX, sz = s / sectorsX;
                for (int lod = 0; lod < lodCount; lod++)
                {
                    var key = (lod, sx >> lod, sz >> lod);
                    if (seen.Add(key))
                    {
                        result.Add(key);
                    }
                }
            }
            return result;
        }

        /// <summary>地形の LOD 段数(cook は常に 5 段 = kTerrainLodCount。粗い段は 1 ノードに畳まれる)。</summary>
        public const int LodCount = 5;

        public static int SectorsFor(int samples) => Math.Max(1, (samples - 1 + SectorQuads - 1) / SectorQuads);
    }
}
