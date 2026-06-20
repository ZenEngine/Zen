using System;

namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 2 次元ベクトル(値型)。可変フィールドなので <c>v.X = 5</c> 可。値比較は record struct が自動生成。
    /// プロパティ越しの成分更新は <c>obj.P = obj.P with { X = 5 }</c> で。
    /// </summary>
    public record struct Vector2
    {
        public float X;
        public float Y;

        public Vector2(float value) { X = value; Y = value; }
        public Vector2(float x, float y) { X = x; Y = y; }

        public float this[int index]
        {
            readonly get => index switch { 0 => X, 1 => Y, _ => throw new IndexOutOfRangeException(nameof(index)) };
            set { switch (index) { case 0: X = value; break; case 1: Y = value; break; default: throw new IndexOutOfRangeException(nameof(index)); } }
        }

        public static Vector2 operator -(Vector2 v) => new(-v.X, -v.Y);
        public static Vector2 operator +(Vector2 a, Vector2 b) => new(a.X + b.X, a.Y + b.Y);
        public static Vector2 operator -(Vector2 a, Vector2 b) => new(a.X - b.X, a.Y - b.Y);
        public static Vector2 operator *(Vector2 a, Vector2 b) => new(a.X * b.X, a.Y * b.Y);
        public static Vector2 operator *(Vector2 v, float scale) => new(v.X * scale, v.Y * scale);
        public static Vector2 operator *(float scale, Vector2 v) => v * scale;
        public static Vector2 operator /(Vector2 a, Vector2 b) => new(a.X / b.X, a.Y / b.Y);
        public static Vector2 operator /(Vector2 v, float scale) { float inv = 1.0f / scale; return new(v.X * inv, v.Y * inv); }

        public readonly float Length() => MathUtility.Sqrt(LengthSquared());
        public readonly float LengthSquared() => X * X + Y * Y;
        public readonly Vector2 Normalized() { float inv = 1.0f / Length(); return this * inv; }
        public readonly bool IsNearlyZero(float tolerance = MathUtility.KindaSmallNumber) =>
            MathUtility.IsNearlyZero(X, tolerance) && MathUtility.IsNearlyZero(Y, tolerance);

        public static float Distance(Vector2 a, Vector2 b) => (b - a).Length();
        public static float DistanceSquared(Vector2 a, Vector2 b) => (b - a).LengthSquared();
        public static Vector2 Lerp(Vector2 a, Vector2 b, float t) => a * (1.0f - t) + b * t;
        public static float Dot(Vector2 a, Vector2 b) => a.X * b.X + a.Y * b.Y;

        public static readonly Vector2 Zero = new(0.0f, 0.0f);
        public static readonly Vector2 One = new(1.0f, 1.0f);

        public override readonly string ToString() => $"({X}, {Y})";
    }
}
