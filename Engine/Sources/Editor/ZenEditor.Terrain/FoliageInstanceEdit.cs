using System;
using System.Collections.Generic;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// 植生インスタンスブラシの純ロジック(ProceduralLandscape.md §13.9。UE Foliage Mode の置く/消すと同形)。
    /// 対象は <c>FoliagePaintedComponent._instanceData</c> = {x, y, z, yaw, scale} × N(ワールド)の平坦な float 列。
    /// 置く = ランタイムが地表に生成した個体を末尾へ足す。消す = スタンプ(x, z)の半径内の個体を落とす。
    /// </summary>
    public static class FoliageInstanceEdit
    {
        public const int Stride = 5;

        /// <summary>個体列を足す(5 の倍数に切り捨て)。戻り値 = 足した個数。</summary>
        public static int Append(List<float> data, ReadOnlySpan<float> instances)
        {
            int count = instances.Length / Stride;
            for (int i = 0; i < count * Stride; i++)
            {
                data.Add(instances[i]);
            }
            return count;
        }

        /// <summary>スタンプ (x, z) のどれかから radius 以内(XZ 平面)の個体を消す。戻り値 = 消した個数。</summary>
        public static int Erase(List<float> data, IReadOnlyList<(float X, float Z)> stamps, float radius)
        {
            if (stamps.Count == 0 || radius <= 0.0f || data.Count < Stride)
            {
                return 0;
            }
            float r2 = radius * radius;
            int count = data.Count / Stride;
            var kept = new List<float>(data.Count);
            int removed = 0;
            for (int i = 0; i < count; i++)
            {
                float x = data[i * Stride], z = data[i * Stride + 2];
                bool hit = false;
                foreach ((float sx, float sz) in stamps)
                {
                    float dx = x - sx, dz = z - sz;
                    if (dx * dx + dz * dz <= r2)
                    {
                        hit = true;
                        break;
                    }
                }
                if (hit)
                {
                    removed++;
                    continue;
                }
                for (int k = 0; k < Stride; k++)
                {
                    kept.Add(data[i * Stride + k]);
                }
            }
            if (removed > 0)
            {
                data.Clear();
                data.AddRange(kept);
            }
            return removed;
        }
    }
}
