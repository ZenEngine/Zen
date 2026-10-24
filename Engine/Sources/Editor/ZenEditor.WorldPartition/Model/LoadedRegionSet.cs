using System;
using System.Collections.Generic;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// ロード領域の集合(セル矩形の並び)。セルは「いずれかの領域に含まれる」ならロード対象。
    /// 追加は重複を避けて足し、解除は各領域から矩形を引いて残りを分割する。
    /// </summary>
    public sealed class LoadedRegionSet
    {
        private readonly List<CellRect> _regions = new();

        public IReadOnlyList<CellRect> Regions => _regions;

        public event Action? Changed;

        public bool IsLoaded(int cellX, int cellZ)
        {
            foreach (CellRect r in _regions)
            {
                if (r.Contains(cellX, cellZ))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>矩形をロード領域に加える。既存に完全に覆われていれば何もしない。覆ってしまう既存領域は吸収する。</summary>
        public bool Load(in CellRect rect)
        {
            foreach (CellRect r in _regions)
            {
                if (r.ContainsRect(rect))
                {
                    return false;
                }
            }
            CellRect added = rect;
            _regions.RemoveAll(r => added.ContainsRect(r));
            _regions.Add(rect);
            Changed?.Invoke();
            return true;
        }

        /// <summary>矩形をロード領域から外す(重なる領域は残りへ分割)。変化があれば true。</summary>
        public bool Unload(in CellRect rect)
        {
            var next = new List<CellRect>(_regions.Count + 3);
            bool changed = false;
            foreach (CellRect r in _regions)
            {
                if (!r.Intersects(rect))
                {
                    next.Add(r);
                    continue;
                }
                changed = true;
                next.AddRange(r.Subtract(rect));
            }
            if (!changed)
            {
                return false;
            }
            _regions.Clear();
            _regions.AddRange(next);
            Changed?.Invoke();
            return true;
        }

        public bool Remove(in CellRect rect)
        {
            bool removed = _regions.Remove(rect);
            if (removed)
            {
                Changed?.Invoke();
            }
            return removed;
        }

        public void Clear()
        {
            if (_regions.Count == 0)
            {
                return;
            }
            _regions.Clear();
            Changed?.Invoke();
        }

        /// <summary>まとめて差し替える(ファイルからの読み込み)。通知は 1 回。</summary>
        public void Reset(IEnumerable<CellRect> regions)
        {
            _regions.Clear();
            foreach (CellRect r in regions)
            {
                if (r.MinX <= r.MaxX && r.MinZ <= r.MaxZ)
                {
                    _regions.Add(r);
                }
            }
            Changed?.Invoke();
        }
    }
}
