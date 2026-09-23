using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Reflection;

namespace ZenEditor.CurveEditor.Embedded
{
    /// <summary>埋め込みカーブ(C++ RuntimeFloatCurve / RuntimeVectorCurve / RuntimeLinearColorCurve)の種類。</summary>
    public enum RuntimeCurveKind
    {
        Float,
        Vector,
        LinearColor,
    }

    /// <summary>
    /// 埋め込みカーブの値(詳細パネルの <see cref="StructValue"/>)⇔ 編集モデル(チャンネルごとの <see cref="FloatCurve"/>)の変換
    /// (純関数・UI 非依存)。フィールドの名前と意味は C++ の <c>ZnEngine/Curves/RuntimeCurve.h</c> が真実。
    /// </summary>
    public static class RuntimeCurveValue
    {
        public const string AssetField = "asset";
        public const string RateNumeratorField = "rateNumerator";
        public const string RateDenominatorField = "rateDenominator";
        public const string PreField = "preExtrapolation";
        public const string PostField = "postExtrapolation";
        public const string KeysField = "keys";

        private static readonly string[] FloatFields = { "channel" };
        private static readonly string[] VectorFields = { "x", "y", "z" };
        private static readonly string[] ColorFields = { "r", "g", "b", "a" };
        private static readonly string[] FloatNames = { "Value" };
        private static readonly string[] VectorNames = { "X", "Y", "Z" };
        private static readonly string[] ColorNames = { "R", "G", "B", "A" };

        /// <summary>struct id(C++ の型名)→ 種類。</summary>
        public static bool TryGetKind(TypeId structId, out RuntimeCurveKind kind)
        {
            switch (structId.Value)
            {
                case "RuntimeFloatCurve": kind = RuntimeCurveKind.Float; return true;
                case "RuntimeVectorCurve": kind = RuntimeCurveKind.Vector; return true;
                case "RuntimeLinearColorCurve": kind = RuntimeCurveKind.LinearColor; return true;
                default: kind = default; return false;
            }
        }

        public static IReadOnlyList<string> ChannelFields(RuntimeCurveKind kind) => kind switch
        {
            RuntimeCurveKind.Vector => VectorFields,
            RuntimeCurveKind.LinearColor => ColorFields,
            _ => FloatFields,
        };

        public static IReadOnlyList<string> ChannelNames(RuntimeCurveKind kind) => kind switch
        {
            RuntimeCurveKind.Vector => VectorNames,
            RuntimeCurveKind.LinearColor => ColorNames,
            _ => FloatNames,
        };

        /// <summary>カーブ資産が設定されているか(設定されていればランタイムは資産を優先して評価する)。</summary>
        public static bool HasAsset(StructValue value) =>
            value.Field(AssetField) is ScalarValue s && AssetId.TryParse(s.AsString(), out AssetId id) && id.IsValid;

        /// <summary>レート(0 を含む壊れた値は既定 1000/1)。</summary>
        public static TimeRate ReadRate(StructValue value)
        {
            long num = (value.Field(RateNumeratorField) as ScalarValue)?.AsInt() ?? 1000;
            long den = (value.Field(RateDenominatorField) as ScalarValue)?.AsInt() ?? 1;
            return num <= 0 || den <= 0 || num > uint.MaxValue || den > uint.MaxValue ? new TimeRate(1000, 1) : new TimeRate((uint)num, (uint)den);
        }

        /// <summary>値 → チャンネルごとの <see cref="FloatCurve"/>(重み付きタンジェント可。キー Id は振り直す)。</summary>
        public static FloatCurve[] ReadChannels(StructValue value, RuntimeCurveKind kind)
        {
            TimeRate rate = ReadRate(value);
            IReadOnlyList<string> fields = ChannelFields(kind);
            var curves = new FloatCurve[fields.Count];
            for (int c = 0; c < fields.Count; c++)
            {
                var curve = new FloatCurve(rate) { SupportsWeightedTangents = true };
                var channel = value.Field(fields[c]) as StructValue;
                var keys = new List<CurveKey>();
                if (channel?.Field(KeysField) is ArrayValue array)
                {
                    uint id = 1;
                    foreach (PropertyValue item in array.Items)
                    {
                        if (item is StructValue k) { keys.Add(ReadKey(k, id++)); }
                    }
                }
                curve.Load(keys.OrderBy(k => k.Tick), ReadExtrapolation(channel, PreField), ReadExtrapolation(channel, PostField));
                curves[c] = curve;
            }
            return curves;
        }

        /// <summary>
        /// 編集モデル → 値。<paramref name="original"/> を複製して、チャンネルのフィールドだけを差し替える
        /// (資産参照・レートなど他のフィールドは保つ)。キーは tick 昇順で書く(ランタイムは並びを検証しないため)。
        /// </summary>
        public static StructValue Write(StructValue original, RuntimeCurveKind kind, IReadOnlyList<FloatCurve> channels)
        {
            var result = (StructValue)original.Clone();
            IReadOnlyList<string> fields = ChannelFields(kind);
            for (int c = 0; c < fields.Count && c < channels.Count; c++)
            {
                FloatCurve curve = channels[c];
                var channel = result.Field(fields[c]) as StructValue ?? new StructValue();
                channel.Fields[PreField] = new ScalarValue((long)curve.PreExtrapolation);
                channel.Fields[PostField] = new ScalarValue((long)curve.PostExtrapolation);
                var array = new ArrayValue();
                foreach (CurveKey k in curve.Keys) { array.Items.Add(WriteKey(k)); }
                channel.Fields[KeysField] = array;
                result.Fields[fields[c]] = channel;
            }
            return result;
        }

        private static CurveExtrapolation ReadExtrapolation(StructValue? channel, string field)
        {
            long v = (channel?.Field(field) as ScalarValue)?.AsInt() ?? 0;
            return v is >= 0 and <= (long)CurveExtrapolation.Oscillate ? (CurveExtrapolation)v : CurveExtrapolation.Constant;
        }

        private static CurveKey ReadKey(StructValue k, uint id)
        {
            long Int(string name) => (k.Field(name) as ScalarValue)?.AsInt() ?? 0;
            float Float(string name) => (float)((k.Field(name) as ScalarValue)?.AsDouble() ?? 0);
            long interp = Int("interp");
            long mode = Int("tangentMode");
            return new CurveKey(
                id,
                Int("tick"),
                Float("value"),
                interp is >= 0 and <= (long)CurveInterpolation.Cubic ? (CurveInterpolation)interp : CurveInterpolation.Cubic,
                mode is >= 0 and <= (long)TangentMode.Broken ? (TangentMode)mode : TangentMode.User,
                Float("tanIn"),
                Float("tanOut"),
                (TangentWeight)(Int("weightMode") & (long)TangentWeight.Both),
                Math.Max(0, Float("tanInWeight")),
                Math.Max(0, Float("tanOutWeight")));
        }

        private static StructValue WriteKey(in CurveKey k)
        {
            var v = new StructValue();
            v.Fields["tick"] = new ScalarValue(k.Tick);
            v.Fields["value"] = new ScalarValue((double)k.Value);
            v.Fields["tanIn"] = new ScalarValue((double)k.InSlope);
            v.Fields["tanOut"] = new ScalarValue((double)k.OutSlope);
            v.Fields["interp"] = new ScalarValue((long)k.Interpolation);
            v.Fields["weightMode"] = new ScalarValue((long)k.Weights);
            v.Fields["tanInWeight"] = new ScalarValue((double)k.InWeight);
            v.Fields["tanOutWeight"] = new ScalarValue((double)k.OutWeight);
            v.Fields["tangentMode"] = new ScalarValue((long)k.TangentMode);
            return v;
        }
    }
}
