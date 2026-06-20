using System;

namespace ZenEditor.Mathematics
{
    /// <summary>4 次元ベクトル(同次座標等、値型)。値比較は自動。</summary>
    public record struct Vector4
    {
        public float X;
        public float Y;
        public float Z;
        public float W;

        public Vector4(float value) { X = value; Y = value; Z = value; W = value; }
        public Vector4(float x, float y, float z, float w) { X = x; Y = y; Z = z; W = w; }
        public Vector4(Vector3 xyz, float w) { X = xyz.X; Y = xyz.Y; Z = xyz.Z; W = w; }

        public readonly Vector3 XYZ => new(X, Y, Z);

        public float this[int index]
        {
            readonly get => index switch { 0 => X, 1 => Y, 2 => Z, 3 => W, _ => throw new IndexOutOfRangeException(nameof(index)) };
            set
            {
                switch (index)
                {
                    case 0: X = value; break;
                    case 1: Y = value; break;
                    case 2: Z = value; break;
                    case 3: W = value; break;
                    default: throw new IndexOutOfRangeException(nameof(index));
                }
            }
        }

        public static Vector4 operator -(Vector4 v) => new(-v.X, -v.Y, -v.Z, -v.W);
        public static Vector4 operator +(Vector4 a, Vector4 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z, a.W + b.W);
        public static Vector4 operator -(Vector4 a, Vector4 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z, a.W - b.W);
        public static Vector4 operator *(Vector4 a, Vector4 b) => new(a.X * b.X, a.Y * b.Y, a.Z * b.Z, a.W * b.W);
        public static Vector4 operator *(Vector4 v, float scale) => new(v.X * scale, v.Y * scale, v.Z * scale, v.W * scale);
        public static Vector4 operator *(float scale, Vector4 v) => v * scale;
        public static Vector4 operator /(Vector4 v, float scale) { float inv = 1.0f / scale; return new(v.X * inv, v.Y * inv, v.Z * inv, v.W * inv); }

        public readonly float Length() => MathUtility.Sqrt(LengthSquared());
        public readonly float LengthSquared() => X * X + Y * Y + Z * Z + W * W;

        public static float Dot(Vector4 a, Vector4 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z + a.W * b.W;
        public static Vector4 Lerp(Vector4 a, Vector4 b, float t) => a * (1.0f - t) + b * t;

        public static readonly Vector4 Zero = new(0.0f, 0.0f, 0.0f, 0.0f);
        public static readonly Vector4 One = new(1.0f, 1.0f, 1.0f, 1.0f);

        public override readonly string ToString() => $"({X}, {Y}, {Z}, {W})";
    }
}
