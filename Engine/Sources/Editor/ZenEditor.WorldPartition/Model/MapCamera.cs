using System;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// 地図のパン/ズーム(ワールド XZ ⇄ 画面 px)。画面中心がワールドの <see cref="CenterX"/>/<see cref="CenterZ"/>。
    /// <see cref="Scale"/> = 1 ワールド単位あたりの px。
    /// </summary>
    public sealed class MapCamera
    {
        public const double MinScale = 1e-4;
        public const double MaxScale = 1e4;

        public double CenterX { get; private set; }
        public double CenterZ { get; private set; }
        public double Scale { get; private set; } = 1.0;
        public double ViewWidth { get; private set; } = 1;
        public double ViewHeight { get; private set; } = 1;

        public event Action? Changed;

        public void SetViewSize(double width, double height)
        {
            width = Math.Max(1, width);
            height = Math.Max(1, height);
            if (width == ViewWidth && height == ViewHeight)
            {
                return;
            }
            ViewWidth = width;
            ViewHeight = height;
            Changed?.Invoke();
        }

        public (double X, double Y) WorldToScreen(double worldX, double worldZ) =>
            ((worldX - CenterX) * Scale + ViewWidth * 0.5, (worldZ - CenterZ) * Scale + ViewHeight * 0.5);

        public (double X, double Z) ScreenToWorld(double screenX, double screenY) =>
            ((screenX - ViewWidth * 0.5) / Scale + CenterX, (screenY - ViewHeight * 0.5) / Scale + CenterZ);

        /// <summary>画面上の可視ワールド範囲。</summary>
        public (double MinX, double MinZ, double MaxX, double MaxZ) VisibleWorld()
        {
            (double x0, double z0) = ScreenToWorld(0, 0);
            (double x1, double z1) = ScreenToWorld(ViewWidth, ViewHeight);
            return (x0, z0, x1, z1);
        }

        public void PanByScreen(double dx, double dy)
        {
            if (dx == 0 && dy == 0)
            {
                return;
            }
            CenterX -= dx / Scale;
            CenterZ -= dy / Scale;
            Changed?.Invoke();
        }

        /// <summary>画面上の点(カーソル)の下のワールド座標を固定したままズームする。</summary>
        public void ZoomAt(double screenX, double screenY, double factor)
        {
            double next = Math.Clamp(Scale * factor, MinScale, MaxScale);
            if (next == Scale)
            {
                return;
            }
            (double wx, double wz) = ScreenToWorld(screenX, screenY);
            Scale = next;
            // 新スケールで同じ画面点が同じワールド点になるよう中心を動かす。
            CenterX = wx - (screenX - ViewWidth * 0.5) / Scale;
            CenterZ = wz - (screenY - ViewHeight * 0.5) / Scale;
            Changed?.Invoke();
        }

        /// <summary>ワールド矩形が余白付きで収まるように中心/スケールを合わせる。</summary>
        public void Fit(double minX, double minZ, double maxX, double maxZ, double paddingPx = 32)
        {
            double w = Math.Max(maxX - minX, 1e-3);
            double h = Math.Max(maxZ - minZ, 1e-3);
            double availW = Math.Max(1, ViewWidth - paddingPx * 2);
            double availH = Math.Max(1, ViewHeight - paddingPx * 2);
            Scale = Math.Clamp(Math.Min(availW / w, availH / h), MinScale, MaxScale);
            CenterX = (minX + maxX) * 0.5;
            CenterZ = (minZ + maxZ) * 0.5;
            Changed?.Invoke();
        }

        public void Set(double centerX, double centerZ, double scale)
        {
            CenterX = centerX;
            CenterZ = centerZ;
            Scale = Math.Clamp(scale, MinScale, MaxScale);
            Changed?.Invoke();
        }
    }
}
