using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.WorldPartition.Model
{
    public enum MapButton { Left, Middle, Right }

    [Flags]
    public enum MapModifiers { None = 0, Shift = 1, Ctrl = 2, Alt = 4 }

    /// <summary>
    /// 地図の操作状態(UI 非依存)。ポインタ/ホイールの入力を受け、カメラ・矩形選択・ロード領域を更新する。
    /// 描画側は <see cref="Invalidated"/> で再描画し、ここに描画用の派生値を問い合わせる。
    /// <para>
    /// 操作: 左ドラッグ = セル矩形の選択(Shift 併用 = 即ロード / Ctrl 併用 = 即アンロード)、
    /// 左クリック = 配置物の選択(空クリックでセル選択解除)、中/右ドラッグまたは Alt+左ドラッグ = パン、ホイール = ズーム。
    /// </para>
    /// </summary>
    public sealed class WorldMapState
    {
        private const double DragThresholdPx = 3.0;
        private const double EntityHitRadiusPx = 6.0;

        private readonly List<EntityMapItem> _items = new();
        private readonly HashSet<EntityId> _selected = new();

        private bool _leftPressed;
        private bool _panning;
        private double _pressX, _pressY;      // 画面
        private double _lastX, _lastY;        // 画面(パン差分用)
        private double _dragStartWX, _dragStartWZ; // ワールド(矩形の起点)
        private double _dragCurWX, _dragCurWZ;
        private MapModifiers _pressModifiers;

        private bool _fitPending;

        public WorldMapState()
        {
            Camera.Changed += () =>
            {
                // ビューの実寸が来る前に Fit を頼まれていたら、寸法確定時に改めて合わせる。
                if (_fitPending && Camera.ViewWidth > 1 && Camera.ViewHeight > 1)
                {
                    _fitPending = false;
                    FitToContent();
                }
                Invalidated?.Invoke();
            };
            Regions.Changed += () => Invalidated?.Invoke();
        }

        public WorldPartitionGrid Grid { get; private set; } = WorldPartitionGrid.Default;
        public MapCamera Camera { get; } = new();
        public LoadedRegionSet Regions { get; } = new();
        public IReadOnlyList<EntityMapItem> Items => _items;
        public IReadOnlyCollection<EntityId> SelectedEntities => _selected;

        /// <summary>ドラッグ中の矩形(ワールド)。</summary>
        public bool IsMarqueeDragging { get; private set; }
        public (double X0, double Z0, double X1, double Z1) Marquee => (_dragStartWX, _dragStartWZ, _dragCurWX, _dragCurWZ);

        /// <summary>ドラッグで確定したセル矩形(Load/Unload の対象)。</summary>
        public CellRect? SelectedCells { get; private set; }

        public bool HasHover { get; private set; }
        public (double X, double Z) HoverWorld { get; private set; }
        public (int X, int Z) HoverCell { get; private set; }

        public event Action? Invalidated;
        public event Action? SelectedCellsChanged;
        /// <summary>配置物の選択要求(クリック)。引数は選択後の集合。</summary>
        public event Action<IReadOnlyList<EntityId>>? EntitySelectionRequested;

        // ---- オーバーレイ(ProceduralLandscape.md §8 ヒートマップ / バジェット地図)----

        /// <summary>画像オーバーレイ(ヒートマップ)。null = なし。</summary>
        public MapImageOverlay? ImageOverlay { get; private set; }

        /// <summary>セクタ格子オーバーレイ(バジェット地図)。null = なし。</summary>
        public MapSectorOverlay? SectorOverlay { get; private set; }

        public void SetImageOverlay(MapImageOverlay? overlay)
        {
            ImageOverlay = overlay;
            Invalidated?.Invoke();
        }

        public void SetSectorOverlay(MapSectorOverlay? overlay)
        {
            SectorOverlay = overlay;
            Invalidated?.Invoke();
        }

        public void ClearOverlays()
        {
            ImageOverlay = null;
            SectorOverlay = null;
            Invalidated?.Invoke();
        }

        // ---- 外部からの状態注入 ----

        public void SetGrid(WorldPartitionGrid grid)
        {
            grid = grid.Sanitized();
            if (grid == Grid)
            {
                return;
            }
            Grid = grid;
            SelectedCells = null; // セルの意味が変わるので選択は捨てる(ロード領域はセル座標のまま維持)。
            SelectedCellsChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void SetItems(IEnumerable<EntityMapItem> items)
        {
            _items.Clear();
            _items.AddRange(items);
            Invalidated?.Invoke();
        }

        public void SetSelectedEntities(IEnumerable<EntityId> ids)
        {
            _selected.Clear();
            foreach (EntityId id in ids)
            {
                _selected.Add(id);
            }
            Invalidated?.Invoke();
        }

        public bool IsSelected(EntityId id) => _selected.Contains(id);

        // ---- 派生値 ----

        /// <summary>配置物すべてを含むワールド矩形。空なら原点まわりの 1 セル。</summary>
        public (double MinX, double MinZ, double MaxX, double MaxZ) ContentBounds()
        {
            if (_items.Count == 0)
            {
                return (Grid.OriginX, Grid.OriginZ, Grid.OriginX + Grid.CellSize, Grid.OriginZ + Grid.CellSize);
            }
            double minX = double.PositiveInfinity, minZ = double.PositiveInfinity;
            double maxX = double.NegativeInfinity, maxZ = double.NegativeInfinity;
            foreach (EntityMapItem item in _items)
            {
                minX = Math.Min(minX, item.MinX);
                minZ = Math.Min(minZ, item.MinZ);
                maxX = Math.Max(maxX, item.MaxX);
                maxZ = Math.Max(maxZ, item.MaxZ);
            }
            // 点だけのレベルで幅 0 にならないよう最低 1 セル分は確保する。
            if (maxX - minX < Grid.CellSize)
            {
                double c = (minX + maxX) * 0.5;
                minX = c - Grid.CellSize * 0.5;
                maxX = c + Grid.CellSize * 0.5;
            }
            if (maxZ - minZ < Grid.CellSize)
            {
                double c = (minZ + maxZ) * 0.5;
                minZ = c - Grid.CellSize * 0.5;
                maxZ = c + Grid.CellSize * 0.5;
            }
            return (minX, minZ, maxX, maxZ);
        }

        /// <summary>配置物すべてを覆うセル矩形。</summary>
        public CellRect ContentCells()
        {
            (double minX, double minZ, double maxX, double maxZ) = ContentBounds();
            return Grid.CellsCovering(minX, minZ, maxX, maxZ);
        }

        public void FitToContent()
        {
            if (Camera.ViewWidth <= 1 || Camera.ViewHeight <= 1)
            {
                _fitPending = true; // まだレイアウト前。寸法が来たら合わせる。
                return;
            }
            (double minX, double minZ, double maxX, double maxZ) = ContentBounds();
            (double cx0, double cz0, double cx1, double cz1) = Grid.WorldBounds(Grid.CellsCovering(minX, minZ, maxX, maxZ));
            Camera.Fit(cx0, cz0, cx1, cz1);
        }

        // ---- コマンド ----

        public bool LoadSelectedCells()
        {
            if (SelectedCells is not { } rect)
            {
                return false;
            }
            return Regions.Load(rect);
        }

        public bool UnloadSelectedCells()
        {
            if (SelectedCells is not { } rect)
            {
                return false;
            }
            return Regions.Unload(rect);
        }

        public void ClearCellSelection()
        {
            if (SelectedCells == null)
            {
                return;
            }
            SelectedCells = null;
            SelectedCellsChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void SelectCells(CellRect rect)
        {
            SelectedCells = rect;
            SelectedCellsChanged?.Invoke();
            Invalidated?.Invoke();
        }

        // ---- 入力 ----

        public void PointerDown(double x, double y, MapButton button, MapModifiers modifiers)
        {
            _pressX = _lastX = x;
            _pressY = _lastY = y;
            _pressModifiers = modifiers;
            if (button == MapButton.Left && (modifiers & MapModifiers.Alt) == 0)
            {
                _leftPressed = true;
                (_dragStartWX, _dragStartWZ) = Camera.ScreenToWorld(x, y);
                (_dragCurWX, _dragCurWZ) = (_dragStartWX, _dragStartWZ);
                return;
            }
            _panning = true;
        }

        public void PointerMove(double x, double y, MapModifiers modifiers)
        {
            UpdateHover(x, y);
            if (_panning)
            {
                Camera.PanByScreen(x - _lastX, y - _lastY);
                _lastX = x;
                _lastY = y;
                return;
            }
            if (_leftPressed)
            {
                if (!IsMarqueeDragging)
                {
                    double dx = x - _pressX, dy = y - _pressY;
                    if (dx * dx + dy * dy < DragThresholdPx * DragThresholdPx)
                    {
                        return;
                    }
                    IsMarqueeDragging = true;
                }
                (_dragCurWX, _dragCurWZ) = Camera.ScreenToWorld(x, y);
                _pressModifiers = modifiers; // 離した瞬間の修飾で Load/Unload を決める
            }
            Invalidated?.Invoke();
        }

        public void PointerUp(double x, double y, MapButton button, MapModifiers modifiers)
        {
            if (_panning)
            {
                _panning = false;
                return;
            }
            if (!_leftPressed)
            {
                return;
            }
            _leftPressed = false;
            if (IsMarqueeDragging)
            {
                IsMarqueeDragging = false;
                (_dragCurWX, _dragCurWZ) = Camera.ScreenToWorld(x, y);
                CellRect rect = Grid.CellsCovering(_dragStartWX, _dragStartWZ, _dragCurWX, _dragCurWZ);
                MapModifiers mods = modifiers | _pressModifiers;
                if ((mods & MapModifiers.Shift) != 0)
                {
                    Regions.Load(rect);
                    ClearCellSelection();
                }
                else if ((mods & MapModifiers.Ctrl) != 0)
                {
                    Regions.Unload(rect);
                    ClearCellSelection();
                }
                else
                {
                    SelectCells(rect);
                }
                Invalidated?.Invoke();
                return;
            }

            // クリック: 配置物のヒットテスト → 選択要求。外れたらセル選択の解除。
            EntityMapItem? hit = HitTest(x, y);
            if (hit != null)
            {
                var next = new List<EntityId>();
                if ((modifiers & MapModifiers.Ctrl) != 0)
                {
                    next.AddRange(_selected);
                    if (!next.Remove(hit.Id))
                    {
                        next.Add(hit.Id);
                    }
                }
                else
                {
                    next.Add(hit.Id);
                }
                SetSelectedEntities(next);
                EntitySelectionRequested?.Invoke(next);
            }
            else
            {
                ClearCellSelection();
            }
        }

        public void PointerLeft()
        {
            HasHover = false;
            Invalidated?.Invoke();
        }

        public void Wheel(double x, double y, double delta)
        {
            if (delta == 0)
            {
                return;
            }
            Camera.ZoomAt(x, y, delta > 0 ? 1.25 : 1.0 / 1.25);
        }

        /// <summary>画面座標に最も近い配置物(footprint 内 or 点の近傍)。無ければ null。</summary>
        public EntityMapItem? HitTest(double x, double y)
        {
            (double wx, double wz) = Camera.ScreenToWorld(x, y);
            double radiusW = EntityHitRadiusPx / Camera.Scale;
            EntityMapItem? best = null;
            double bestScore = double.PositiveInfinity;
            foreach (EntityMapItem item in _items)
            {
                double dx = item.X - wx, dz = item.Z - wz;
                double d2 = dx * dx + dz * dz;
                bool inside = item.HasFootprint && wx >= item.MinX && wx <= item.MaxX && wz >= item.MinZ && wz <= item.MaxZ;
                if (!inside && d2 > radiusW * radiusW)
                {
                    continue;
                }
                // 点に近いほど優先。同点なら小さい footprint(手前に置いた小物)を優先する。
                double area = item.HasFootprint ? (item.MaxX - item.MinX) * (item.MaxZ - item.MinZ) : 0;
                double score = inside ? area + d2 * 1e-6 : d2;
                if (score < bestScore)
                {
                    bestScore = score;
                    best = item;
                }
            }
            return best;
        }

        private void UpdateHover(double x, double y)
        {
            HasHover = true;
            (double wx, double wz) = Camera.ScreenToWorld(x, y);
            HoverWorld = (wx, wz);
            HoverCell = (Grid.CellX(wx), Grid.CellZ(wz));
        }
    }
}
