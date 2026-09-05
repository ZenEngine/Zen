using System;
using System.Collections.Generic;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// 時刻(+ラベル)だけを持つキー列。イベントトラック・マーカー列に使う。
    /// 同時刻のキーは共存する(イベントは同じフレームに複数あって良い)。tick 昇順・同時刻は挿入順。
    /// </summary>
    public sealed class EventKeyChannel : ITrackKeyChannel
    {
        private readonly List<TrackKey> _keys = new();
        private uint _nextId = 1;

        public IReadOnlyList<TrackKey> Keys => _keys;

        public event Action<TrackChange>? Changed;

        public int IndexOf(uint id)
        {
            for (int i = 0; i < _keys.Count; i++)
            {
                if (_keys[i].Id == id) { return i; }
            }
            return -1;
        }

        public bool TryGetKey(uint id, out TrackKey key)
        {
            int i = IndexOf(id);
            key = i >= 0 ? _keys[i] : default;
            return i >= 0;
        }

        public uint AddKey(long tick, string? label = null)
        {
            var key = new TrackKey(_nextId++, tick, label);
            _keys.Insert(InsertionIndex(tick), key);
            Changed?.Invoke(new TrackChange(TrackChangeKind.KeyAdded, KeyAfter: key));
            return key.Id;
        }

        public bool RemoveKey(uint id)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackKey before = _keys[i];
            _keys.RemoveAt(i);
            Changed?.Invoke(new TrackChange(TrackChangeKind.KeyRemoved, KeyBefore: before));
            return true;
        }

        public bool MoveKey(uint id, long tick)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackKey before = _keys[i];
            if (before.Tick == tick) { return true; }
            _keys.RemoveAt(i);
            TrackKey after = before.WithTick(tick);
            _keys.Insert(InsertionIndex(tick), after);
            Changed?.Invoke(new TrackChange(TrackChangeKind.KeyChanged, before, after));
            return true;
        }

        public bool SetLabel(uint id, string? label)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackKey before = _keys[i];
            TrackKey after = before with { Label = label };
            _keys[i] = after;
            Changed?.Invoke(new TrackChange(TrackChangeKind.KeyChanged, before, after));
            return true;
        }

        /// <summary>全置換(ロード)。Id は振り直す。</summary>
        public void Load(IEnumerable<(long Tick, string? Label)> keys)
        {
            _keys.Clear();
            foreach ((long tick, string? label) in keys)
            {
                _keys.Insert(InsertionIndex(tick), new TrackKey(_nextId++, tick, label));
            }
            Changed?.Invoke(TrackChange.Reset);
        }

        public void Clear()
        {
            if (_keys.Count == 0) { return; }
            _keys.Clear();
            Changed?.Invoke(TrackChange.Reset);
        }

        // 同時刻の後ろ(挿入順維持)。
        private int InsertionIndex(long tick)
        {
            int lo = 0, hi = _keys.Count;
            while (lo < hi)
            {
                int mid = (lo + hi) >> 1;
                if (_keys[mid].Tick <= tick) { lo = mid + 1; } else { hi = mid; }
            }
            return lo;
        }
    }
}
