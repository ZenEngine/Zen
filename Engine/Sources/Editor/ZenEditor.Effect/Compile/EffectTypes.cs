using System;

namespace ZenEditor.Effect.Compile
{
    /// <summary><see cref="EffectValueType"/> の Slang 表現・サイズ・読み書き関数名。</summary>
    public static class EffectTypes
    {
        public const int RampSamples = 32; // EffectModule.slang EFFECT_RAMP_SAMPLES と同値

        public static string SlangName(EffectValueType type) => type switch
        {
            EffectValueType.Float => "float",
            EffectValueType.Float2 => "float2",
            EffectValueType.Float3 => "float3",
            EffectValueType.Float4 => "float4",
            EffectValueType.Int => "int",
            EffectValueType.Uint => "uint",
            EffectValueType.Bool => "bool",
            EffectValueType.FloatRamp => "FloatRamp",
            EffectValueType.ColorRamp => "ColorRamp",
            _ => throw new ArgumentOutOfRangeException(nameof(type)),
        };

        public static int ComponentCount(EffectValueType type) => type switch
        {
            EffectValueType.Float2 => 2,
            EffectValueType.Float3 => 3,
            EffectValueType.Float4 => 4,
            _ => 1,
        };

        /// <summary>属性(粒の SoA)にできる型。</summary>
        public static bool IsAttributeType(EffectValueType type) =>
            type is EffectValueType.Float or EffectValueType.Float2 or EffectValueType.Float3
                or EffectValueType.Float4 or EffectValueType.Uint;

        public static bool IsRamp(EffectValueType type) => type is EffectValueType.FloatRamp or EffectValueType.ColorRamp;

        /// <summary>1 要素のバイト数(属性 SoA / Input 領域)。</summary>
        public static int ByteSize(EffectValueType type) => type switch
        {
            EffectValueType.Float2 => 8,
            EffectValueType.Float3 => 12,
            EffectValueType.Float4 => 16,
            EffectValueType.FloatRamp => RampSamples * 4,
            EffectValueType.ColorRamp => RampSamples * 16,
            _ => 4,
        };

        /// <summary>EffectSimulation.slang の型別サフィックス(EffectParamFloat3 / EffectLoadUint など)。</summary>
        public static string AccessorSuffix(EffectValueType type) => type switch
        {
            EffectValueType.Float => "Float",
            EffectValueType.Float2 => "Float2",
            EffectValueType.Float3 => "Float3",
            EffectValueType.Float4 => "Float4",
            EffectValueType.Int => "Int",
            EffectValueType.Uint => "Uint",
            EffectValueType.Bool => "Bool",
            EffectValueType.FloatRamp => "FloatRamp",
            EffectValueType.ColorRamp => "ColorRamp",
            _ => throw new ArgumentOutOfRangeException(nameof(type)),
        };

        /// <summary>Vector4 の先頭成分から Slang リテラル(float は invariant 表記・必ず小数点付き)。</summary>
        public static string Literal(EffectValueType type, Mathematics.Vector4 v)
        {
            static string F(float f)
            {
                if (float.IsNaN(f) || float.IsInfinity(f)) { f = 0f; }
                string s = f.ToString("R", System.Globalization.CultureInfo.InvariantCulture);
                return s.Contains('.') || s.Contains('E') || s.Contains('e') ? s : s + ".0";
            }
            return type switch
            {
                EffectValueType.Float => F(v.X),
                EffectValueType.Float2 => $"float2({F(v.X)}, {F(v.Y)})",
                EffectValueType.Float3 => $"float3({F(v.X)}, {F(v.Y)}, {F(v.Z)})",
                EffectValueType.Float4 => $"float4({F(v.X)}, {F(v.Y)}, {F(v.Z)}, {F(v.W)})",
                EffectValueType.Int => ((int)v.X).ToString(System.Globalization.CultureInfo.InvariantCulture),
                EffectValueType.Uint => ((uint)Math.Max(0f, v.X)).ToString(System.Globalization.CultureInfo.InvariantCulture) + "u",
                EffectValueType.Bool => v.X != 0f ? "true" : "false",
                _ => throw new ArgumentOutOfRangeException(nameof(type)),
            };
        }
    }
}
