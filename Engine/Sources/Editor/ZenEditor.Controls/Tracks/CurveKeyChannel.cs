using System;
using System.Collections.Generic;
using ZenEditor.Controls.Curves;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// カーブ束(Transform の 9 本、Property の 1〜4 本…)をドープシートの 1 行として見せる読み替え層。
    /// 1 キー = 「その tick にキーを持つカーブ全部」。移動はその tick の全カーブキーを同時に移し、追加はカーブの
    /// 現在値(評価値)でキーを打つ。Id は tick ごとに安定(カーブ側の変更で再構築しても、残っている tick は同じ Id)。
    /// カーブそのものは所有しない(値の編集はカーブエディタが同じモデルへ行い、ここは Changed で追従する)。
    /// </summary>
    public sealed class CurveKeyChannel : ITrackKeyChannel
    {
        private readonly List<ICurveModel> _curves = new();
        private readonly List<TrackKey> _keys = new();
        private readonly Dictionary<long, uint> _idByTick = new();
        private uint _nextId = 1;
        private int _suspend;
        private bool _dirty;

        public CurveKeyChannel(IEnumerable<ICurveModel> curves)
        {
            foreach (ICurveModel c in curves)
            {
                _curves.Add(c);
                c.Changed += OnCurveChanged;
            }
            Rebuild();
        }

        public CurveKeyChannel(CurveSet set) : this(set.Channels) { }

        public IReadOnlyList<ICurveModel> Curves => _curves;
        public IReadOnlyList<TrackKey> Keys => _keys;

        public event Action<TrackChange>? Changed;

        public bool TryGetKey(uint id, out TrackKey key)
        {
            foreach (TrackKey k in _keys)
            {
                if (k.Id == id) { key = k; return true; }
            }
            key = default;
            return false;
        }

        public bool TryGetTick(uint id, out long tick)
        {
            bool ok = TryGetKey(id, out TrackKey k);
            tick = k.Tick;
            return ok;
        }

        /// <summary>その tick に全カーブのキーを打つ(既にあるカーブはそのまま)。</summary>
        public uint AddKey(long tick, string? label = null)
        {
            using (Suspend())
            {
                foreach (ICurveModel c in _curves)
                {
                    if (FindKeyAt(c, tick) < 0)
                    {
                        c.AddKey(tick, (float)c.Evaluate(tick));
                    }
                }
            }
            return _idByTick.TryGetValue(tick, out uint id) ? id : 0;
        }

        public bool RemoveKey(uint id)
        {
            if (!TryGetTick(id, out long tick)) { return false; }
            using (Suspend())
            {
                foreach (ICurveModel c in _curves)
                {
                    int i = FindKeyAt(c, tick);
                    if (i >= 0) { c.RemoveKey(c.Keys[i].Id); }
                }
            }
            return true;
        }

        public bool MoveKey(uint id, long tick)
        {
            if (!TryGetTick(id, out long from)) { return false; }
            if (from == tick) { return true; }
            using (Suspend())
            {
                // 行き先の Id を引き継ぐ(衝突先に元からあった tick の Id は消える = 置換の意味論)。
                _idByTick.Remove(from);
                _idByTick[tick] = id;
                foreach (ICurveModel c in _curves)
                {
                    int i = FindKeyAt(c, tick);
                    if (i >= 0) { c.RemoveKey(c.Keys[i].Id); }
                    int j = FindKeyAt(c, from);
                    if (j >= 0) { c.SetKey(c.Keys[j].WithTick(tick)); }
                }
            }
            return true;
        }

        /// <summary>まとめて変更する間、再構築と通知を 1 回に畳む。</summary>
        public IDisposable Suspend()
        {
            _suspend++;
            return new Resume(this);
        }

        private sealed class Resume : IDisposable
        {
            private CurveKeyChannel? _owner;
            public Resume(CurveKeyChannel owner) => _owner = owner;
            public void Dispose()
            {
                CurveKeyChannel? o = _owner;
                _owner = null;
                if (o == null) { return; }
                if (--o._suspend == 0 && o._dirty)
                {
                    o._dirty = false;
                    o.Rebuild();
                    o.Changed?.Invoke(TrackChange.Reset);
                }
            }
        }

        private void OnCurveChanged(CurveChange change)
        {
            if (_suspend > 0) { _dirty = true; return; }
            Rebuild();
            Changed?.Invoke(TrackChange.Reset);
        }

        private void Rebuild()
        {
            var ticks = new SortedSet<long>();
            foreach (ICurveModel c in _curves)
            {
                foreach (CurveKey k in c.Keys) { ticks.Add(k.Tick); }
            }
            _keys.Clear();
            var stale = new List<long>();
            foreach (KeyValuePair<long, uint> kv in _idByTick)
            {
                if (!ticks.Contains(kv.Key)) { stale.Add(kv.Key); }
            }
            foreach (long t in stale) { _idByTick.Remove(t); }
            foreach (long t in ticks)
            {
                if (!_idByTick.TryGetValue(t, out uint id))
                {
                    id = _nextId++;
                    _idByTick[t] = id;
                }
                _keys.Add(new TrackKey(id, t));
            }
        }

        private static int FindKeyAt(ICurveModel c, long tick)
        {
            IReadOnlyList<CurveKey> keys = c.Keys;
            int lo = 0, hi = keys.Count - 1;
            while (lo <= hi)
            {
                int mid = (lo + hi) >> 1;
                long t = keys[mid].Tick;
                if (t == tick) { return mid; }
                if (t < tick) { lo = mid + 1; } else { hi = mid - 1; }
            }
            return -1;
        }
    }
}
