using System;

namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 四元数(C++ <c>Quaternion</c> のミラー、値型)。回転表現。
    /// オイラーは ZXY 外部回転(C++ の <c>FromEulerZXYEx</c> / <c>ToEulerZXYEx</c>)。
    /// </summary>
    public record struct Quaternion
    {
        public float X;
        public float Y;
        public float Z;
        public float W;

        public Quaternion(float x, float y, float z, float w) { X = x; Y = y; Z = z; W = w; }

        public static Quaternion operator *(Quaternion a, Quaternion b) => new(
            (a.W * b.X) + (a.X * b.W) + (a.Y * b.Z) - (a.Z * b.Y),
            (a.W * b.Y) - (a.X * b.Z) + (a.Y * b.W) + (a.Z * b.X),
            (a.W * b.Z) + (a.X * b.Y) - (a.Y * b.X) + (a.Z * b.W),
            (a.W * b.W) - (a.X * b.X) - (a.Y * b.Y) - (a.Z * b.Z));

        public readonly Quaternion Conjugated() => new(-X, -Y, -Z, W);

        public readonly float Length() => MathUtility.Sqrt(X * X + Y * Y + Z * Z + W * W);

        public readonly Quaternion Normalized()
        {
            float inv = 1.0f / Length();
            return new(X * inv, Y * inv, Z * inv, W * inv);
        }

        /// <summary>このクォータニオンでベクトルを回転する。</summary>
        public readonly Vector3 RotateVector(Vector3 v)
        {
            var q = new Vector3(X, Y, Z);
            Vector3 t = 2.0f * Vector3.Cross(q, v);
            return v + (W * t) + Vector3.Cross(q, t);
        }

        public static Quaternion FromRotationX(float angleRadians)
        {
            float h = angleRadians * 0.5f;
            return new(MathF.Sin(h), 0.0f, 0.0f, MathF.Cos(h));
        }

        public static Quaternion FromRotationY(float angleRadians)
        {
            float h = angleRadians * 0.5f;
            return new(0.0f, MathF.Sin(h), 0.0f, MathF.Cos(h));
        }

        public static Quaternion FromRotationZ(float angleRadians)
        {
            float h = angleRadians * 0.5f;
            return new(0.0f, 0.0f, MathF.Sin(h), MathF.Cos(h));
        }

        /// <summary>外部回転で Z 軸 → X 軸 → Y 軸の順に回転するクォータニオンを作る。</summary>
        public static Quaternion FromEulerZXYEx(float xAngleRadian, float yAngleRadian, float zAngleRadian)
        {
            float sx = MathF.Sin(xAngleRadian * 0.5f), cx = MathF.Cos(xAngleRadian * 0.5f);
            float sy = MathF.Sin(yAngleRadian * 0.5f), cy = MathF.Cos(yAngleRadian * 0.5f);
            float sz = MathF.Sin(zAngleRadian * 0.5f), cz = MathF.Cos(zAngleRadian * 0.5f);

            return new(
                cx * sy * sz + sx * cy * cz,
                cx * sy * cz - sx * cy * sz,
                cx * cy * sz - sx * sy * cz,
                sx * sy * sz + cx * cy * cz);
        }

        /// <summary>ZXY 外部回転のオイラー角へ分解する(x=pitch, y=yaw, z=roll)。</summary>
        public readonly Vector3 ToEulerZXYEx()
        {
            float sx = 2.0f * (X * W - Y * Z);
            float ww = W * W;

            if (MathF.Abs(sx) < 0.99999f)
            {
                return new(
                    MathF.Asin(sx),
                    MathF.Atan2(2.0f * (X * Z + Y * W), 2.0f * (ww + Z * Z) - 1.0f),
                    MathF.Atan2(2.0f * (X * Y + Z * W), 2.0f * (ww + Y * Y) - 1.0f));
            }
            return new(
                MathF.Asin(sx),
                MathF.Atan2(2.0f * (Y * W - X * Z), 2.0f * (ww + X * X) - 1.0f),
                0.0f);
        }

        public static readonly Quaternion Identity = new(0.0f, 0.0f, 0.0f, 1.0f);

        public override readonly string ToString() => $"({X}, {Y}, {Z}, {W})";
    }
}
