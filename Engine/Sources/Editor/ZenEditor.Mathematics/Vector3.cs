using System;

namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 3 次元ベクトル(C++ <c>Vector3f</c> のミラー、値型)。可変フィールドで <c>v.X = 5</c> 可。
    /// 値比較は record struct が自動生成。プロパティ越しの更新は <c>obj.P = obj.P with { X = 5 }</c>。
    /// </summary>
    public record struct Vector3
    {
        public float X;
        public float Y;
        public float Z;

        public Vector3(float value) { X = value; Y = value; Z = value; }
        public Vector3(float x, float y, float z) { X = x; Y = y; Z = z; }

        public float this[int index]
        {
            readonly get => index switch { 0 => X, 1 => Y, 2 => Z, _ => throw new IndexOutOfRangeException(nameof(index)) };
            set
            {
                switch (index)
                {
                    case 0: X = value; break;
                    case 1: Y = value; break;
                    case 2: Z = value; break;
                    default: throw new IndexOutOfRangeException(nameof(index));
                }
            }
        }

        public static Vector3 operator -(Vector3 v) => new(-v.X, -v.Y, -v.Z);
        public static Vector3 operator +(Vector3 a, Vector3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
        public static Vector3 operator -(Vector3 a, Vector3 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
        public static Vector3 operator *(Vector3 a, Vector3 b) => new(a.X * b.X, a.Y * b.Y, a.Z * b.Z);
        public static Vector3 operator *(Vector3 v, float scale) => new(v.X * scale, v.Y * scale, v.Z * scale);
        public static Vector3 operator *(float scale, Vector3 v) => v * scale;
        public static Vector3 operator /(Vector3 a, Vector3 b) => new(a.X / b.X, a.Y / b.Y, a.Z / b.Z);
        public static Vector3 operator /(Vector3 v, float scale) { float inv = 1.0f / scale; return new(v.X * inv, v.Y * inv, v.Z * inv); }

        public readonly float Length() => MathUtility.Sqrt(LengthSquared());
        public readonly float LengthSquared() => X * X + Y * Y + Z * Z;

        /// <summary>正規化(0 除算チェックなし。C++ NormalizedUnsafe)。</summary>
        public readonly Vector3 Normalized() { float inv = 1.0f / Length(); return this * inv; }

        public readonly bool IsNearlyZero(float tolerance = MathUtility.KindaSmallNumber) =>
            MathUtility.IsNearlyZero(X, tolerance) && MathUtility.IsNearlyZero(Y, tolerance) && MathUtility.IsNearlyZero(Z, tolerance);

        public static float Distance(Vector3 a, Vector3 b) => (b - a).Length();
        public static float DistanceSquared(Vector3 a, Vector3 b) => (b - a).LengthSquared();
        public static Vector3 Lerp(Vector3 a, Vector3 b, float t) => a * (1.0f - t) + b * t;

        public static Vector3 Cross(Vector3 a, Vector3 b) => new(
            a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X);

        public static float Dot(Vector3 a, Vector3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;

        public static Vector3 Reflect(Vector3 direction, Vector3 normal) =>
            direction - normal * (Dot(normal, direction) * 2.0f);

        public static float AngleBetween(Vector3 a, Vector3 b) =>
            MathUtility.Acos(Dot(a, b) / MathUtility.Sqrt(a.LengthSquared() * b.LengthSquared()));

        // C++ の座標系に合わせた定数。
        public static readonly Vector3 Zero = new(0.0f, 0.0f, 0.0f);
        public static readonly Vector3 One = new(1.0f, 1.0f, 1.0f);
        public static readonly Vector3 Forward = new(0.0f, 0.0f, -1.0f);
        public static readonly Vector3 Backward = new(0.0f, 0.0f, 1.0f);
        public static readonly Vector3 Left = new(-1.0f, 0.0f, 0.0f);
        public static readonly Vector3 Right = new(1.0f, 0.0f, 0.0f);
        public static readonly Vector3 Up = new(0.0f, 1.0f, 0.0f);
        public static readonly Vector3 Down = new(0.0f, -1.0f, 0.0f);

        public override readonly string ToString() => $"({X}, {Y}, {Z})";
    }
}
