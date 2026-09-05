using System;
using System.Collections.Generic;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>チャンネル群の型。チャンネル数と名前・ステップ専用かを決める。</summary>
    public enum CurveSetKind : byte
    {
        Float,
        Vector2,
        Vector3,
        Vector4,
        /// <summary>R/G/B/A の 4 チャンネル(線形値)。</summary>
        Color,
        /// <summary>0/1 のステップ専用 1 チャンネル。</summary>
        Bool,
        /// <summary>整数値のステップ専用 1 チャンネル。</summary>
        Enum,
    }

    /// <summary>
    /// 複合型のカーブ = スカラーカーブの束。Vector3 なら X/Y/Z の 3 本で、チャンネルごとに独立したキーを持てる
    /// (X にはキーがあるが Y には無い、を表現できる)。全チャンネルは同じレートを共有する。
    /// 回転(クォータニオン)は成分補間が成立しないのでここには含めない(編集は Euler 3 本、cook で変換)。
    /// </summary>
    public sealed class CurveSet
    {
        private static readonly string[] s_xyzw = { "X", "Y", "Z", "W" };
        private static readonly string[] s_rgba = { "R", "G", "B", "A" };

        private readonly FloatCurve[] _channels;

        public CurveSet(CurveSetKind kind, TimeRate rate)
        {
            Kind = kind;
            int n = ChannelCount(kind);
            bool step = IsStepOnly(kind);
            _channels = new FloatCurve[n];
            for (int i = 0; i < n; i++)
            {
                _channels[i] = new FloatCurve(rate, step);
            }
        }

        public CurveSetKind Kind { get; }

        public IReadOnlyList<FloatCurve> Channels => _channels;

        public FloatCurve this[int channel] => _channels[channel];

        public TimeRate Rate
        {
            get => _channels[0].Rate;
            set
            {
                foreach (FloatCurve c in _channels) { c.Rate = value; }
            }
        }

        public static int ChannelCount(CurveSetKind kind) => kind switch
        {
            CurveSetKind.Vector2 => 2,
            CurveSetKind.Vector3 => 3,
            CurveSetKind.Vector4 => 4,
            CurveSetKind.Color => 4,
            _ => 1,
        };

        public static bool IsStepOnly(CurveSetKind kind) => kind is CurveSetKind.Bool or CurveSetKind.Enum;

        public static string ChannelName(CurveSetKind kind, int channel) => kind switch
        {
            CurveSetKind.Color => s_rgba[channel],
            CurveSetKind.Vector2 or CurveSetKind.Vector3 or CurveSetKind.Vector4 => s_xyzw[channel],
            _ => string.Empty,
        };

        public string NameOf(int channel) => ChannelName(Kind, channel);

        /// <summary>全チャンネルを評価して <paramref name="result"/> に書く(長さ = チャンネル数)。</summary>
        public void Evaluate(double tick, Span<float> result)
        {
            if (result.Length < _channels.Length) { throw new ArgumentException("result が短い"); }
            for (int i = 0; i < _channels.Length; i++)
            {
                result[i] = _channels[i].Evaluate(tick);
            }
        }

        /// <summary>全チャンネルの同 tick にキーを打つ(値はチャンネル順)。</summary>
        public void AddKeys(long tick, ReadOnlySpan<float> values, CurveInterpolation interpolation = CurveInterpolation.Cubic, TangentMode tangentMode = TangentMode.Auto)
        {
            if (values.Length < _channels.Length) { throw new ArgumentException("values が短い"); }
            for (int i = 0; i < _channels.Length; i++)
            {
                _channels[i].AddKey(tick, values[i], interpolation, tangentMode);
            }
        }

        /// <summary>いずれかのチャンネルにキーがある tick の集合(昇順)。ドープシートの「まとめキー」表示用。</summary>
        public List<long> UnionKeyTicks()
        {
            var set = new SortedSet<long>();
            foreach (FloatCurve c in _channels)
            {
                foreach (CurveKey k in c.Keys) { set.Add(k.Tick); }
            }
            return new List<long>(set);
        }

        /// <summary>全チャンネルの最小/最大 tick。キーが 1 本も無ければ null。</summary>
        public (long First, long Last)? KeyRange()
        {
            long? first = null, last = null;
            foreach (FloatCurve c in _channels)
            {
                if (c.FirstTick is long f && (first == null || f < first)) { first = f; }
                if (c.LastTick is long l && (last == null || l > last)) { last = l; }
            }
            return first.HasValue && last.HasValue ? (first.Value, last.Value) : null;
        }
    }
}
