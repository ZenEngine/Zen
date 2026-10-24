using System;
using System.Collections.Generic;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// スカラーカーブの編集モデル(<see cref="ICurveModel"/> の標準実装)。
    /// キーは tick 昇順・ユニークを常に保ち、Auto 系タンジェントは変更のたびに近傍を再計算する。
    /// Vector3/Color 等はこれを複数束ねる(<see cref="CurveSet"/>)。
    /// <para>
    /// 保存形式には依存しない(シーケンス資産側が <see cref="Keys"/> をシリアライズし、<see cref="Load"/> で戻す)。
    /// ランタイム向けは <see cref="Cook"/> でフラット化する。
    /// </para>
    /// </summary>
    public sealed class FloatCurve : ICurveModel
    {
        private readonly List<CurveKey> _keys = new();
        private readonly List<long> _ticks = new(); // _keys と同期した tick 列(探索用)
        private uint _nextId = 1;
        private TimeRate _rate;
        private CurveExtrapolation _pre = CurveExtrapolation.Constant;
        private CurveExtrapolation _post = CurveExtrapolation.Constant;
        private int _evalHint = -1;

        public FloatCurve(TimeRate rate, bool isStepOnly = false)
        {
            _rate = rate.IsValid ? rate : TimeRate.Fps30;
            IsStepOnly = isStepOnly;
        }

        public FloatCurve() : this(TimeRate.Fps30) { }

        public event Action<CurveChange>? Changed;

        public TimeRate Rate
        {
            get => _rate;
            set
            {
                if (!value.IsValid || value == _rate) { return; }
                _rate = value;
                RecomputeAutoTangents(0, _keys.Count - 1);
                Changed?.Invoke(new CurveChange(CurveChangeKind.Reset, null, null));
            }
        }

        public IReadOnlyList<CurveKey> Keys => _keys;

        public bool IsStepOnly { get; }

        /// <summary>重み付きタンジェントを編集できるか(保存先が重みを持てるホストが立てる。既定 false)。</summary>
        public bool SupportsWeightedTangents { get; set; }

        public CurveExtrapolation PreExtrapolation
        {
            get => _pre;
            set { if (value != _pre) { _pre = value; Changed?.Invoke(new CurveChange(CurveChangeKind.Reset, null, null)); } }
        }

        public CurveExtrapolation PostExtrapolation
        {
            get => _post;
            set { if (value != _post) { _post = value; Changed?.Invoke(new CurveChange(CurveChangeKind.Reset, null, null)); } }
        }

        public long? FirstTick => _keys.Count > 0 ? _keys[0].Tick : null;
        public long? LastTick => _keys.Count > 0 ? _keys[^1].Tick : null;

        public int IndexOf(uint keyId)
        {
            for (int i = 0; i < _keys.Count; i++)
            {
                if (_keys[i].Id == keyId) { return i; }
            }
            return -1;
        }

        public bool TryGetKey(uint keyId, out CurveKey key)
        {
            int i = IndexOf(keyId);
            key = i >= 0 ? _keys[i] : default;
            return i >= 0;
        }

        /// <summary>tick を含む区間の先頭インデックス(<see cref="CurveMath.FindSegment"/>)。</summary>
        public int FindSegment(double tick) => CurveMath.FindSegment(_ticks, tick);

        public uint AddKey(long tick, float value, CurveInterpolation interpolation = CurveInterpolation.Cubic, TangentMode tangentMode = TangentMode.Auto)
        {
            if (IsStepOnly) { interpolation = CurveInterpolation.Constant; }
            uint id = _nextId++;
            var key = new CurveKey(id, tick, value, interpolation, tangentMode, 0, 0);
            int existing = IndexOfTick(tick);
            if (existing >= 0)
            {
                CurveKey removed = _keys[existing];
                RemoveAt(existing);
                Changed?.Invoke(new CurveChange(CurveChangeKind.KeyRemoved, removed, null));
            }
            int at = InsertSorted(key);
            RecomputeAutoTangents(at - 1, at + 1);
            Changed?.Invoke(new CurveChange(CurveChangeKind.KeyAdded, null, _keys[at]));
            NotifyNeighbors(at - 1, at + 1, except: id);
            return id;
        }

        public bool RemoveKey(uint keyId)
        {
            int i = IndexOf(keyId);
            if (i < 0) { return false; }
            CurveKey removed = _keys[i];
            RemoveAt(i);
            RecomputeAutoTangents(i - 1, i);
            Changed?.Invoke(new CurveChange(CurveChangeKind.KeyRemoved, removed, null));
            NotifyNeighbors(i - 1, i, except: null);
            return true;
        }

        public bool SetKey(CurveKey key)
        {
            int i = IndexOf(key.Id);
            if (i < 0) { return false; }
            CurveKey before = _keys[i];
            if (IsStepOnly) { key = key with { Interpolation = CurveInterpolation.Constant }; }
            if (key.TangentMode == TangentMode.User) { key = key with { InSlope = key.OutSlope }; }
            if (key == before) { return true; }

            // 移動先に別キーがあればそれを消す(置換)。
            if (key.Tick != before.Tick)
            {
                int other = IndexOfTick(key.Tick);
                if (other >= 0 && other != i)
                {
                    CurveKey removedOther = _keys[other];
                    RemoveAt(other);
                    Changed?.Invoke(new CurveChange(CurveChangeKind.KeyRemoved, removedOther, null));
                    i = IndexOf(key.Id);
                }
                RemoveAt(i);
                int oldNeighborLo = i - 1;
                int at = InsertSorted(key);
                int lo = Math.Min(oldNeighborLo, at - 1);
                int hi = Math.Max(i, at + 1);
                RecomputeAutoTangents(lo, hi);
                Changed?.Invoke(new CurveChange(CurveChangeKind.KeyChanged, before, _keys[at]));
                NotifyNeighbors(lo, hi, except: key.Id);
            }
            else
            {
                _keys[i] = key;
                RecomputeAutoTangents(i - 1, i + 1);
                Changed?.Invoke(new CurveChange(CurveChangeKind.KeyChanged, before, _keys[i]));
                NotifyNeighbors(i - 1, i + 1, except: key.Id);
            }
            return true;
        }

        /// <summary>全キーを置き換える(読み込み)。Id は保持し、次の採番はその最大+1。傾きは Auto 系だけ再計算。</summary>
        public void Load(IEnumerable<CurveKey> keys, CurveExtrapolation pre = CurveExtrapolation.Constant, CurveExtrapolation post = CurveExtrapolation.Constant)
        {
            _keys.Clear();
            _ticks.Clear();
            uint maxId = 0;
            foreach (CurveKey k in keys)
            {
                CurveKey key = k;
                if (IsStepOnly) { key = key with { Interpolation = CurveInterpolation.Constant }; }
                int existing = IndexOfTick(key.Tick);
                if (existing >= 0) { RemoveAt(existing); }
                InsertSorted(key);
                if (key.Id > maxId) { maxId = key.Id; }
            }
            _nextId = maxId + 1;
            _pre = pre;
            _post = post;
            RecomputeAutoTangents(0, _keys.Count - 1);
            _evalHint = -1;
            Changed?.Invoke(new CurveChange(CurveChangeKind.Reset, null, null));
        }

        public void Clear()
        {
            if (_keys.Count == 0) { return; }
            _keys.Clear();
            _ticks.Clear();
            _evalHint = -1;
            Changed?.Invoke(new CurveChange(CurveChangeKind.Reset, null, null));
        }

        public float Evaluate(double tick)
        {
            int n = _keys.Count;
            if (n == 0) { return 0; }
            if (n == 1) { return _keys[0].Value; }
            long first = _keys[0].Tick;
            long last = _keys[n - 1].Tick;

            if (tick < first)
            {
                switch (_pre)
                {
                    case CurveExtrapolation.Constant:
                        return _keys[0].Value;
                    case CurveExtrapolation.Linear:
                        return (float)(_keys[0].Value + _keys[0].InSlope * _rate.TicksToSeconds(tick - first));
                }
            }
            else if (tick > last)
            {
                switch (_post)
                {
                    case CurveExtrapolation.Constant:
                        return _keys[n - 1].Value;
                    case CurveExtrapolation.Linear:
                        return (float)(_keys[n - 1].Value + _keys[n - 1].OutSlope * _rate.TicksToSeconds(tick - last));
                }
            }
            CurveExtrapolation mode = tick < first ? _pre : _post;
            double t = CurveMath.WrapTick(mode, tick, first, last, out long cycles);
            float offset = mode == CurveExtrapolation.CycleWithOffset ? cycles * (_keys[n - 1].Value - _keys[0].Value) : 0;

            int i = CurveMath.FindSegment(_ticks, t, _evalHint);
            _evalHint = i;
            if (i < 0) { return _keys[0].Value + offset; }
            if (i >= n - 1) { return _keys[n - 1].Value + offset; }
            CurveKey a = _keys[i];
            CurveKey b = _keys[i + 1];
            double segTicks = b.Tick - a.Tick;
            double u = (t - a.Tick) / segTicks;
            return CurveMath.EvaluateKeySegment(a, b, _rate.TicksToSeconds(segTicks), u) + offset;
        }

        /// <summary>ランタイム向けのフラット表現。</summary>
        public CookedFloatCurve Cook() => CookedFloatCurve.FromKeys(_rate, _keys, _pre, _post);

        // ---- 内部 ----

        private int IndexOfTick(long tick)
        {
            int i = _ticks.BinarySearch(tick);
            return i >= 0 ? i : -1;
        }

        private int InsertSorted(CurveKey key)
        {
            int i = _ticks.BinarySearch(key.Tick);
            if (i < 0) { i = ~i; }
            _keys.Insert(i, key);
            _ticks.Insert(i, key.Tick);
            _evalHint = -1;
            return i;
        }

        private void RemoveAt(int i)
        {
            _keys.RemoveAt(i);
            _ticks.RemoveAt(i);
            _evalHint = -1;
        }

        /// <summary>
        /// [lo,hi] の Auto 系キーの傾きを再計算する。近傍の変更は隣の Auto キーにしか及ばないので範囲は狭くてよい。
        /// </summary>
        private void RecomputeAutoTangents(int lo, int hi)
        {
            lo = Math.Max(0, lo);
            hi = Math.Min(_keys.Count - 1, hi);
            for (int i = lo; i <= hi; i++)
            {
                CurveKey k = _keys[i];
                if (!k.HasAutoTangents) { continue; }
                (float tin, float tout) = ComputeAutoSlopes(i);
                if (tin == k.InSlope && tout == k.OutSlope) { continue; }
                _keys[i] = k.WithSlopes(tin, tout);
            }
        }

        // RecomputeAutoTangents の後で近傍の変更通知だけを出す(主変更の通知順を先にするため)。
        // 傾きが実際に変わったかは分からないので、Auto 系の近傍は変更通知を出す(受け手は Before==After を無視できる)。
        private void NotifyNeighbors(int lo, int hi, uint? except)
        {
            lo = Math.Max(0, lo);
            hi = Math.Min(_keys.Count - 1, hi);
            for (int i = lo; i <= hi; i++)
            {
                CurveKey k = _keys[i];
                if (k.Id == except || !k.HasAutoTangents) { continue; }
                Changed?.Invoke(new CurveChange(CurveChangeKind.KeyChanged, k, k));
            }
        }

        private (float In, float Out) ComputeAutoSlopes(int i)
        {
            CurveKey k = _keys[i];
            if (k.TangentMode == TangentMode.Flat) { return (0, 0); }
            double? ps = null, ns = null;
            float? pv = null, nv = null;
            if (i > 0)
            {
                ps = _rate.TicksToSeconds(_keys[i - 1].Tick);
                pv = _keys[i - 1].Value;
            }
            if (i + 1 < _keys.Count)
            {
                ns = _rate.TicksToSeconds(_keys[i + 1].Tick);
                nv = _keys[i + 1].Value;
            }
            double s = _rate.TicksToSeconds(k.Tick);
            return k.TangentMode == TangentMode.AutoSmooth
                ? CurveMath.SmoothTangent(ps, pv, s, k.Value, ns, nv)
                : CurveMath.MonotoneTangent(ps, pv, s, k.Value, ns, nv);
        }
    }
}
