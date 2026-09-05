using System;
using System.Collections.Generic;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// 区間列。<see cref="AllowOverlap"/>=false(既定)のときは、隣(現在の並びでの前後)を越えられない:
    /// 移動は隣の内側へ詰め、リサイズは動かした側の端だけを詰める。長さは常に <see cref="MinLength"/> 以上。
    /// </summary>
    public sealed class SectionChannel : ITrackSectionChannel
    {
        private readonly List<TrackSection> _sections = new();
        private uint _nextId = 1;

        public SectionChannel(bool allowOverlap = false)
        {
            AllowOverlap = allowOverlap;
        }

        public IReadOnlyList<TrackSection> Sections => _sections;
        public bool AllowOverlap { get; }
        public long MinLength { get; set; } = 1;

        public event Action<TrackChange>? Changed;

        public int IndexOf(uint id)
        {
            for (int i = 0; i < _sections.Count; i++)
            {
                if (_sections[i].Id == id) { return i; }
            }
            return -1;
        }

        public bool TryGetSection(uint id, out TrackSection section)
        {
            int i = IndexOf(id);
            section = i >= 0 ? _sections[i] : default;
            return i >= 0;
        }

        /// <summary>指定 tick を含む区間(重なり許可時は最初のもの)。</summary>
        public bool TryGetSectionAt(long tick, out TrackSection section)
        {
            foreach (TrackSection s in _sections)
            {
                if (s.Contains(tick)) { section = s; return true; }
            }
            section = default;
            return false;
        }

        public uint AddSection(long start, long end, string? label = null, object? payload = null)
        {
            if (end < start + MinLength) { end = start + MinLength; }
            if (!AllowOverlap)
            {
                // start を含む/直前の区間の後ろへ寄せ、次の区間の手前で切る。
                long lo = long.MinValue, hi = long.MaxValue;
                foreach (TrackSection s in _sections)
                {
                    if (s.End <= start) { lo = Math.Max(lo, s.End); }
                    else if (s.Start <= start) { lo = Math.Max(lo, s.End); }   // start が区間内 → その後ろ
                    else { hi = Math.Min(hi, s.Start); }
                }
                if (lo != long.MinValue && start < lo) { start = lo; }
                foreach (TrackSection s in _sections)
                {
                    if (s.Start >= start) { hi = Math.Min(hi, s.Start); }
                }
                if (hi != long.MaxValue && end > hi) { end = hi; }
                if (end < start + MinLength) { return 0; }
            }
            var section = new TrackSection(_nextId++, start, end, label, payload);
            _sections.Insert(InsertionIndex(start), section);
            Changed?.Invoke(new TrackChange(TrackChangeKind.SectionAdded, SectionAfter: section));
            return section.Id;
        }

        public bool RemoveSection(uint id)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackSection before = _sections[i];
            _sections.RemoveAt(i);
            Changed?.Invoke(new TrackChange(TrackChangeKind.SectionRemoved, SectionBefore: before));
            return true;
        }

        public bool MoveSection(uint id, long start)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackSection before = _sections[i];
            long length = before.Length;
            if (!AllowOverlap)
            {
                long lo = i > 0 ? _sections[i - 1].End : long.MinValue;
                long hi = i + 1 < _sections.Count ? _sections[i + 1].Start : long.MaxValue;
                if (hi != long.MaxValue && start + length > hi) { start = hi - length; }
                if (lo != long.MinValue && start < lo) { start = lo; }
            }
            return Replace(i, before.WithRange(start, start + length));
        }

        public bool SetSectionRange(uint id, long start, long end)
        {
            int i = IndexOf(id);
            if (i < 0) { return false; }
            TrackSection before = _sections[i];
            if (!AllowOverlap)
            {
                long lo = i > 0 ? _sections[i - 1].End : long.MinValue;
                long hi = i + 1 < _sections.Count ? _sections[i + 1].Start : long.MaxValue;
                if (lo != long.MinValue && start < lo) { start = lo; }
                if (hi != long.MaxValue && end > hi) { end = hi; }
            }
            if (end < start + MinLength)
            {
                // 動かした側を詰める(両方動いたなら終端を優先して伸ばす)。
                if (start != before.Start && end == before.End) { start = end - MinLength; }
                else { end = start + MinLength; }
            }
            return Replace(i, before.WithRange(start, end));
        }

        public bool SetSection(TrackSection section)
        {
            int i = IndexOf(section.Id);
            if (i < 0) { return false; }
            TrackSection cur = _sections[i];
            if (cur.Start != section.Start || cur.End != section.End)
            {
                if (!SetSectionRange(section.Id, section.Start, section.End)) { return false; }
                i = IndexOf(section.Id);
                cur = _sections[i];
            }
            TrackSection after = cur with { Label = section.Label, Payload = section.Payload };
            if (after == cur) { return true; }
            _sections[i] = after;
            Changed?.Invoke(new TrackChange(TrackChangeKind.SectionChanged, SectionBefore: cur, SectionAfter: after));
            return true;
        }

        /// <summary>全置換(ロード)。Id は振り直す。重なり禁止でも検証しない(呼び出し側の責任)。</summary>
        public void Load(IEnumerable<(long Start, long End, string? Label, object? Payload)> sections)
        {
            _sections.Clear();
            foreach ((long start, long end, string? label, object? payload) in sections)
            {
                _sections.Insert(InsertionIndex(start), new TrackSection(_nextId++, start, Math.Max(end, start + MinLength), label, payload));
            }
            Changed?.Invoke(TrackChange.Reset);
        }

        public void Clear()
        {
            if (_sections.Count == 0) { return; }
            _sections.Clear();
            Changed?.Invoke(TrackChange.Reset);
        }

        private bool Replace(int index, TrackSection after)
        {
            TrackSection before = _sections[index];
            if (before == after) { return true; }
            _sections.RemoveAt(index);
            _sections.Insert(InsertionIndex(after.Start), after);
            Changed?.Invoke(new TrackChange(TrackChangeKind.SectionChanged, SectionBefore: before, SectionAfter: after));
            return true;
        }

        private int InsertionIndex(long start)
        {
            int lo = 0, hi = _sections.Count;
            while (lo < hi)
            {
                int mid = (lo + hi) >> 1;
                if (_sections[mid].Start <= start) { lo = mid + 1; } else { hi = mid; }
            }
            return lo;
        }
    }
}
