using System;

namespace ZenEditor.Mathematics
{
    /// <summary>C++ 側 Math::* に相当する数値ユーティリティ(度/ラジアン・近似比較・補間)。</summary>
    public static class MathUtility
    {
        public const float Pi = 3.1415926535897932f;
        public const float TwoPi = 2.0f * Pi;
        public const float HalfPi = 0.5f * Pi;

        /// <summary>「だいたいゼロ」とみなす既定許容差(C++ KindaSmallNumber)。</summary>
        public const float KindaSmallNumber = 1e-4f;
        public const float SmallNumber = 1e-8f;

        public static float Sqrt(float value) => MathF.Sqrt(value);
        public static float Abs(float value) => MathF.Abs(value);
        public static float Acos(float value) => MathF.Acos(value);

        public static bool IsNearlyZero(float value, float tolerance = KindaSmallNumber) =>
            MathF.Abs(value) <= tolerance;

        public static bool IsNearlyEqual(float a, float b, float tolerance = KindaSmallNumber) =>
            MathF.Abs(a - b) <= tolerance;

        public static float ToRadians(float degrees) => degrees * (Pi / 180.0f);
        public static float ToDegrees(float radians) => radians * (180.0f / Pi);

        public static float Clamp(float value, float min, float max) =>
            value < min ? min : value > max ? max : value;

        public static float Lerp(float a, float b, float t) => a + (b - a) * t;
    }
}
