using System;
using System.Collections.Generic;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>セル座標の矩形(両端を含む整数範囲)。<c>MinX &lt;= MaxX</c> / <c>MinZ &lt;= MaxZ</c> に正規化して持つ。</summary>
    public readonly record struct CellRect(int MinX, int MinZ, int MaxX, int MaxZ)
    {
        public static CellRect FromCorners(int x0, int z0, int x1, int z1) =>
            new(Math.Min(x0, x1), Math.Min(z0, z1), Math.Max(x0, x1), Math.Max(z0, z1));

        public int Width => MaxX - MinX + 1;
        public int Height => MaxZ - MinZ + 1;
        public long CellCount => (long)Width * Height;

        public bool Contains(int x, int z) => x >= MinX && x <= MaxX && z >= MinZ && z <= MaxZ;

        public bool Intersects(in CellRect other) =>
            other.MinX <= MaxX && other.MaxX >= MinX && other.MinZ <= MaxZ && other.MaxZ >= MinZ;

        public bool ContainsRect(in CellRect other) =>
            other.MinX >= MinX && other.MaxX <= MaxX && other.MinZ >= MinZ && other.MaxZ <= MaxZ;

        /// <summary>この矩形から <paramref name="hole"/> を除いた残り(最大 4 片)。重ならなければ自身のみ。</summary>
        public IReadOnlyList<CellRect> Subtract(in CellRect hole)
        {
            if (!Intersects(hole))
            {
                return new[] { this };
            }
            var parts = new List<CellRect>(4);
            // 上下の帯(全幅)、左右の帯(穴の縦範囲に限定)の順で切ると隙間も重複も出ない。
            if (hole.MinZ > MinZ)
            {
                parts.Add(new CellRect(MinX, MinZ, MaxX, hole.MinZ - 1));
            }
            if (hole.MaxZ < MaxZ)
            {
                parts.Add(new CellRect(MinX, hole.MaxZ + 1, MaxX, MaxZ));
            }
            int midMinZ = Math.Max(MinZ, hole.MinZ);
            int midMaxZ = Math.Min(MaxZ, hole.MaxZ);
            if (hole.MinX > MinX)
            {
                parts.Add(new CellRect(MinX, midMinZ, hole.MinX - 1, midMaxZ));
            }
            if (hole.MaxX < MaxX)
            {
                parts.Add(new CellRect(hole.MaxX + 1, midMinZ, MaxX, midMaxZ));
            }
            return parts;
        }

        public override string ToString() => $"[{MinX},{MinZ}]..[{MaxX},{MaxZ}]";
    }
}
