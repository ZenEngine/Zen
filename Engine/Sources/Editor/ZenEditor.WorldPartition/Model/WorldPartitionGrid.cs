using System;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// ワールド XZ 平面 ⇄ セル座標の写像(純関数)。Y が上なので地図は X(右)× Z(下)。
    /// セル (i, j) はワールドの <c>[origin + i*size, origin + (i+1)*size)</c> を覆う。
    /// </summary>
    public readonly record struct WorldPartitionGrid(double CellSize, double OriginX = 0, double OriginZ = 0)
    {
        public const double MinCellSize = 1.0;

        public static readonly WorldPartitionGrid Default = new(64.0);

        /// <summary>不正値(0 以下/NaN)を最小セルサイズへ丸めた複製。</summary>
        public WorldPartitionGrid Sanitized()
        {
            double size = double.IsFinite(CellSize) && CellSize >= MinCellSize ? CellSize : MinCellSize;
            double ox = double.IsFinite(OriginX) ? OriginX : 0;
            double oz = double.IsFinite(OriginZ) ? OriginZ : 0;
            return new WorldPartitionGrid(size, ox, oz);
        }

        public int CellX(double worldX) => (int)Math.Floor((worldX - OriginX) / CellSize);
        public int CellZ(double worldZ) => (int)Math.Floor((worldZ - OriginZ) / CellSize);

        public double CellMinX(int cellX) => OriginX + cellX * CellSize;
        public double CellMinZ(int cellZ) => OriginZ + cellZ * CellSize;

        /// <summary>ワールド矩形(端を含む)を覆うセル矩形。</summary>
        public CellRect CellsCovering(double x0, double z0, double x1, double z1)
        {
            double minX = Math.Min(x0, x1), maxX = Math.Max(x0, x1);
            double minZ = Math.Min(z0, z1), maxZ = Math.Max(z0, z1);
            return CellRect.FromCorners(CellX(minX), CellZ(minZ), CellX(maxX), CellZ(maxZ));
        }

        /// <summary>セル矩形のワールド範囲(min は含む・max は含まない境界)。</summary>
        public (double MinX, double MinZ, double MaxX, double MaxZ) WorldBounds(in CellRect cells) =>
            (CellMinX(cells.MinX), CellMinZ(cells.MinZ), CellMinX(cells.MaxX + 1), CellMinZ(cells.MaxZ + 1));
    }
}
