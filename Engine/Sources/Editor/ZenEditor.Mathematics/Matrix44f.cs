using System;

namespace ZenEditor.Mathematics
{
    /// <summary>
    /// 4x4 行列(C++ <c>Matrix44f</c> のミラー、値型)。列優先メモリレイアウト・列優先表現で、
    /// 乗算順は数学と同じ(<c>A * B</c> は B を先に適用)。要素アクセスは <c>m[row, column]</c>。
    /// 内部は 4 つの列ベクトル(<see cref="Vector4"/>)を値で保持する。
    /// </summary>
    public record struct Matrix44f
    {
        public Vector4 Column0;
        public Vector4 Column1;
        public Vector4 Column2;
        public Vector4 Column3;

        public Matrix44f(Vector4 column0, Vector4 column1, Vector4 column2, Vector4 column3)
        {
            Column0 = column0; Column1 = column1; Column2 = column2; Column3 = column3;
        }

        public Matrix44f(ReadOnlySpan<float> columnMajor16)
        {
            if (columnMajor16.Length != 16)
            {
                throw new ArgumentException("expected 16 floats (column-major)", nameof(columnMajor16));
            }
            Column0 = new(columnMajor16[0], columnMajor16[1], columnMajor16[2], columnMajor16[3]);
            Column1 = new(columnMajor16[4], columnMajor16[5], columnMajor16[6], columnMajor16[7]);
            Column2 = new(columnMajor16[8], columnMajor16[9], columnMajor16[10], columnMajor16[11]);
            Column3 = new(columnMajor16[12], columnMajor16[13], columnMajor16[14], columnMajor16[15]);
        }

        /// <summary>row 行 column 列の要素。</summary>
        public float this[int row, int column]
        {
            readonly get => GetColumn(column)[row];
            set
            {
                switch (column)
                {
                    case 0: Column0[row] = value; break;
                    case 1: Column1[row] = value; break;
                    case 2: Column2[row] = value; break;
                    case 3: Column3[row] = value; break;
                    default: throw new IndexOutOfRangeException(nameof(column));
                }
            }
        }

        public readonly Vector4 GetColumn(int column) => column switch
        {
            0 => Column0,
            1 => Column1,
            2 => Column2,
            3 => Column3,
            _ => throw new IndexOutOfRangeException(nameof(column)),
        };

        public void SetColumn(int column, Vector4 v)
        {
            switch (column)
            {
                case 0: Column0 = v; break;
                case 1: Column1 = v; break;
                case 2: Column2 = v; break;
                case 3: Column3 = v; break;
                default: throw new IndexOutOfRangeException(nameof(column));
            }
        }

        public static readonly Matrix44f Zero = default;

        public static readonly Matrix44f Identity = new(
            new Vector4(1, 0, 0, 0),
            new Vector4(0, 1, 0, 0),
            new Vector4(0, 0, 1, 0),
            new Vector4(0, 0, 0, 1));

        public static Matrix44f operator *(Matrix44f a, Matrix44f b)
        {
            var r = default(Matrix44f);
            for (int column = 0; column < 4; column++)
            {
                for (int row = 0; row < 4; row++)
                {
                    float sum = 0.0f;
                    for (int k = 0; k < 4; k++)
                    {
                        sum += a[row, k] * b[k, column];
                    }
                    r[row, column] = sum;
                }
            }
            return r;
        }

        public static Vector4 operator *(Matrix44f m, Vector4 v) => new(
            m[0, 0] * v.X + m[0, 1] * v.Y + m[0, 2] * v.Z + m[0, 3] * v.W,
            m[1, 0] * v.X + m[1, 1] * v.Y + m[1, 2] * v.Z + m[1, 3] * v.W,
            m[2, 0] * v.X + m[2, 1] * v.Y + m[2, 2] * v.Z + m[2, 3] * v.W,
            m[3, 0] * v.X + m[3, 1] * v.Y + m[3, 2] * v.Z + m[3, 3] * v.W);

        /// <summary>点として変換(w=1。平行移動が効く)。</summary>
        public readonly Vector3 TransformPoint(Vector3 p) => (this * new Vector4(p, 1.0f)).XYZ;

        /// <summary>方向ベクトルとして変換(w=0。平行移動は無視)。</summary>
        public readonly Vector3 TransformVector(Vector3 v) => (this * new Vector4(v, 0.0f)).XYZ;

        public readonly Matrix44f Transpose()
        {
            var r = default(Matrix44f);
            for (int column = 0; column < 4; column++)
            {
                for (int row = 0; row < 4; row++)
                {
                    r[column, row] = this[row, column];
                }
            }
            return r;
        }

        // ===== 生成 =====

        public static Matrix44f FromTranslation(Vector3 t)
        {
            var m = Identity;
            m[0, 3] = t.X; m[1, 3] = t.Y; m[2, 3] = t.Z;
            return m;
        }

        public static Matrix44f FromScale(Vector3 s)
        {
            var m = default(Matrix44f);
            m[0, 0] = s.X; m[1, 1] = s.Y; m[2, 2] = s.Z; m[3, 3] = 1.0f;
            return m;
        }

        public static Matrix44f FromRotationX(float angleRadians)
        {
            float c = MathF.Cos(angleRadians), s = MathF.Sin(angleRadians);
            var m = Identity;
            m[1, 1] = c; m[2, 1] = s; m[1, 2] = -s; m[2, 2] = c;
            return m;
        }

        public static Matrix44f FromRotationY(float angleRadians)
        {
            float c = MathF.Cos(angleRadians), s = MathF.Sin(angleRadians);
            var m = Identity;
            m[0, 0] = c; m[2, 0] = -s; m[0, 2] = s; m[2, 2] = c;
            return m;
        }

        public static Matrix44f FromRotationZ(float angleRadians)
        {
            float c = MathF.Cos(angleRadians), s = MathF.Sin(angleRadians);
            var m = Identity;
            m[0, 0] = c; m[1, 0] = s; m[0, 1] = -s; m[1, 1] = c;
            return m;
        }

        /// <summary>スケール → 回転 → 平行移動を合成した行列(C++ の QuaternionToVectors 移植)。</summary>
        public static Matrix44f FromScaleRotationTranslation(Vector3 scale, Quaternion rotation, Vector3 translation)
        {
            float x = rotation.X, y = rotation.Y, z = rotation.Z, w = rotation.W;
            float tx = x + x, ty = y + y, tz = z + z;
            float xx = tx * x, yy = ty * y, zz = tz * z;
            float xy = tx * y, xz = tx * z, xw = tx * w;
            float yz = ty * z, yw = ty * w, zw = tz * w;

            return new Matrix44f(
                new Vector4(((1.0f - yy) - zz) * scale.X, (xy + zw) * scale.X, (xz - yw) * scale.X, 0.0f),
                new Vector4((xy - zw) * scale.Y, ((1.0f - zz) - xx) * scale.Y, (yz + xw) * scale.Y, 0.0f),
                new Vector4((xz + yw) * scale.Z, (yz - xw) * scale.Z, ((1.0f - xx) - yy) * scale.Z, 0.0f),
                new Vector4(translation.X, translation.Y, translation.Z, 1.0f));
        }

        /// <summary>右手系・深度 [0,1]・Far 無限の Reverse-Z 透視投影(C++ と同じ)。</summary>
        public static Matrix44f PerspectiveInfiniteReverseRh(float fovYRadians, float aspectRatio, float nearPlane)
        {
            float f = 1.0f / MathF.Tan(0.5f * fovYRadians);
            var m = default(Matrix44f);
            m[0, 0] = f / aspectRatio;
            m[1, 1] = f;
            m[3, 2] = -1.0f;
            m[2, 3] = nearPlane;
            return m;
        }

        /// <summary>逆行列(部分ピボット付きガウス・ジョルダン。C++ 非SIMD版の移植)。</summary>
        public readonly Matrix44f Inverse()
        {
            var a = new float[4, 8];
            for (int row = 0; row < 4; row++)
            {
                for (int col = 0; col < 4; col++)
                {
                    a[row, col] = this[row, col];
                }
                a[row, row + 4] = 1.0f;
            }

            for (int pivotColumn = 0; pivotColumn < 4; pivotColumn++)
            {
                int pivotRow = pivotColumn;
                for (int row = pivotColumn + 1; row < 4; row++)
                {
                    if (MathF.Abs(a[row, pivotColumn]) > MathF.Abs(a[pivotRow, pivotColumn]))
                    {
                        pivotRow = row;
                    }
                }
                if (pivotRow != pivotColumn)
                {
                    for (int col = 0; col < 8; col++)
                    {
                        (a[pivotColumn, col], a[pivotRow, col]) = (a[pivotRow, col], a[pivotColumn, col]);
                    }
                }

                float invPivot = 1.0f / a[pivotColumn, pivotColumn];
                for (int col = 0; col < 8; col++)
                {
                    a[pivotColumn, col] *= invPivot;
                }
                for (int row = 0; row < 4; row++)
                {
                    if (row == pivotColumn)
                    {
                        continue;
                    }
                    float factor = a[row, pivotColumn];
                    for (int col = 0; col < 8; col++)
                    {
                        a[row, col] -= factor * a[pivotColumn, col];
                    }
                }
            }

            var result = default(Matrix44f);
            for (int row = 0; row < 4; row++)
            {
                for (int col = 0; col < 4; col++)
                {
                    result[row, col] = a[row, col + 4];
                }
            }
            return result;
        }
    }
}
