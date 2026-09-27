using System;
using System.Collections.Generic;

namespace ZenEditor.Terrain
{
    /// <summary>WorldData ペイントのスタンプ 1 個(ワールド XZ + 筆圧)。ランタイムの TerrainBrushStampsMsg と 1:1。</summary>
    public readonly record struct TerrainPaintStamp(float X, float Z, float Pressure);

    /// <summary>WorldData ペイントのブラシ値(押した時点の値。ストローク中は変えない)。</summary>
    public sealed record TerrainPaintBrushParams(float Radius, float Hardness, float Strength, bool Subtract);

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

        /// <summary>高さブラシと同じ重み(距離の二乗から)。</summary>
        public static float Weight(float distanceSq, float radius, float hardness)
        {
            float r2 = radius * radius;
            float inner = radius * Math.Clamp(hardness, 0.0f, 0.999f);
            float i2 = inner * inner;
            if (distanceSq <= i2)
            {
                return 1.0f;
            }
            if (distanceSq >= r2)
            {
                return 0.0f;
            }
            float t = (distanceSq - i2) / (r2 - i2);
            return 1.0f - (t * t * (3.0f - 2.0f * t));
        }

        /// <summary>
        /// スタンプ列を <paramref name="field"/>(width × height の u8)へ適用する。座標: テクセル (x, z) のワールド XZ =
        /// origin + (x, z) × spacing。戻り値 = 触ったセクタ(sz × sectorsX + sx。境界サンプルを共有する隣も含む)。
        /// </summary>
        public static HashSet<int> Apply(byte[] field, int width, int height, float originX, float originZ, float spacing,
            TerrainPaintBrushParams brush, IReadOnlyList<TerrainPaintStamp> stamps)
        {
            var touched = new HashSet<int>();
            if (field.Length != width * height || width <= 0 || height <= 0 || brush.Radius <= 0.0f)
            {
                return touched;
            }
            int sectorsX = Math.Max(1, (width - 1 + SectorQuads - 1) / SectorQuads);
            float delta = Math.Clamp(brush.Strength, 0.0f, 1.0f) * 255.0f * (brush.Subtract ? -1.0f : 1.0f);
            foreach (TerrainPaintStamp stamp in stamps)
            {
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
                    for (int x = x0; x <= x1; x++)
                    {
                        float dx = (x - cx) * spacing;
                        float w = Weight(dx * dx + dz * dz, brush.Radius, brush.Hardness);
                        if (w <= 0.0f)
                        {
                            continue;
                        }
                        int i = z * width + x;
                        float v = field[i] + delta * w * pressure;
                        field[i] = (byte)Math.Clamp((int)MathF.Round(v), 0, 255);
                    }
                }
                // 触ったセクタ: テクセル x はセクタ x/256(境界 x = 256k は両セクタが持つ)。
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
