using Xunit;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    public class MathematicsTests
    {
        private const float Eps = 1e-4f;

        // ===== struct 方針: 単一成分更新 / 値コピー / 値比較 =====

        [Fact]
        public void Vector3_SingleComponentUpdate_Works()
        {
            var v = new Vector3(1, 2, 3);
            v.X = 5; // 可変フィールドなので成分だけ更新できる
            Assert.Equal(5, v.X);
            Assert.Equal(2, v.Y);
        }

        [Fact]
        public void Vector3_IsValueType_CopyIsIndependent()
        {
            var a = new Vector3(1, 2, 3);
            var b = a;     // 値コピー
            b.X = 9;
            Assert.Equal(1, a.X);            // a は影響を受けない
            Assert.Equal(new Vector3(1, 2, 3), a);
            Assert.True(new Vector3(1, 2, 3) == new Vector3(1, 2, 3)); // 値比較(自動生成)
        }

        [Fact]
        public void Vector3_Constants_AreSafe_AsReadonlyValues()
        {
            // static readonly 値型なので、コピーをいじっても定数は壊れない。
            var u = Vector3.Up;
            u.X = 999;
            Assert.Equal(new Vector3(0, 1, 0), Vector3.Up);
        }

        [Fact]
        public void Vector3_With_UpdatesSingleComponent()
        {
            var v = new Vector3(1, 2, 3);
            Assert.Equal(new Vector3(5, 2, 3), v with { X = 5 }); // プロパティ越し更新の慣用句
        }

        // ===== 演算 =====

        [Fact]
        public void Vector3_Operators()
        {
            var a = new Vector3(1, 2, 3);
            var b = new Vector3(4, 5, 6);
            Assert.Equal(new Vector3(5, 7, 9), a + b);
            Assert.Equal(new Vector3(2, 4, 6), a * 2);
            Assert.Equal(new Vector3(2, 4, 6), 2 * a);
            Assert.Equal(32f, Vector3.Dot(a, b));
            Assert.Equal(new Vector3(-3, 6, -3), Vector3.Cross(a, b));
        }

        [Fact]
        public void Vector3_LengthAndNormalize()
        {
            var v = new Vector3(0, 3, 4);
            Assert.Equal(25f, v.LengthSquared());
            Assert.Equal(5f, v.Length(), Eps);
            Assert.Equal(1f, v.Normalized().Length(), Eps);
        }

        [Fact]
        public void Vector3_Reflect_OffFloor()
        {
            Vector3 r = Vector3.Reflect(new Vector3(1, -1, 0), new Vector3(0, 1, 0));
            Assert.Equal(new Vector3(1, 1, 0), r);
        }

        [Fact]
        public void Vector2_And_Vector4_Basics()
        {
            Assert.Equal(new Vector2(4, 6), new Vector2(1, 2) + new Vector2(3, 4));
            Assert.Equal(30f, Vector4.Dot(new Vector4(1, 2, 3, 4), new Vector4(1, 2, 3, 4)));
        }

        // ===== Color / LinearColor =====

        [Fact]
        public void Color_Pack_RoundTrips_And_RIsLowByte()
        {
            var c = new Color(0x11, 0x22, 0x33, 0x44);
            uint packed = c.ToPacked();
            Assert.Equal(0x11u, packed & 0xFF);
            Assert.Equal(c, Color.FromPacked(packed));
        }

        [Fact]
        public void LinearColor_SrgbRoundTrip()
        {
            var srgb = new Color(10, 128, 240, 200);
            Color back = LinearColor.FromSrgb(srgb).ToSrgb();
            Assert.Equal(srgb.R, back.R);
            Assert.Equal(srgb.G, back.G);
            Assert.Equal(srgb.B, back.B);
            Assert.Equal(srgb.A, back.A);
        }

        // ===== Quaternion =====

        [Fact]
        public void Quaternion_Identity_DoesNotRotate()
        {
            Assert.Equal(new Vector3(1, 2, 3), Quaternion.Identity.RotateVector(new Vector3(1, 2, 3)));
        }

        [Fact]
        public void Quaternion_RotationZ_90_TurnsRightToUp()
        {
            Vector3 r = Quaternion.FromRotationZ(MathUtility.HalfPi).RotateVector(Vector3.Right);
            Assert.Equal(0f, r.X, Eps);
            Assert.Equal(1f, r.Y, Eps);
            Assert.Equal(0f, r.Z, Eps);
        }

        [Fact]
        public void Quaternion_TimesConjugate_IsIdentity()
        {
            Quaternion q = Quaternion.FromRotationY(0.9f);
            Quaternion p = q * q.Conjugated();
            Assert.Equal(0f, p.X, Eps);
            Assert.Equal(0f, p.Y, Eps);
            Assert.Equal(0f, p.Z, Eps);
            Assert.Equal(1f, p.W, Eps);
        }

        // ===== Matrix44f =====

        [Fact]
        public void Matrix_Identity_IsMultiplicativeUnit()
        {
            Matrix44f t = Matrix44f.FromTranslation(new Vector3(5, 6, 7));
            Assert.Equal(t, Matrix44f.Identity * t);
            Assert.Equal(t, t * Matrix44f.Identity);
        }

        [Fact]
        public void Matrix_Translation_TransformsPoint_NotVector()
        {
            Matrix44f t = Matrix44f.FromTranslation(new Vector3(10, 0, 0));
            Assert.Equal(new Vector3(11, 2, 3), t.TransformPoint(new Vector3(1, 2, 3)));
            Assert.Equal(new Vector3(1, 2, 3), t.TransformVector(new Vector3(1, 2, 3)));
        }

        [Fact]
        public void Matrix_RotationZ_90Degrees()
        {
            Vector3 p = Matrix44f.FromRotationZ(MathUtility.HalfPi).TransformPoint(new Vector3(1, 0, 0));
            Assert.Equal(0f, p.X, Eps);
            Assert.Equal(1f, p.Y, Eps);
        }

        [Fact]
        public void Matrix_Srt_AppliesScaleRotateTranslate()
        {
            Matrix44f m = Matrix44f.FromScaleRotationTranslation(
                new Vector3(2, 2, 2), Quaternion.FromRotationZ(MathUtility.HalfPi), new Vector3(10, 0, 0));
            // (1,0,0) → scale*2 →(2,0,0) → Z+90°→(0,2,0) → +T(10,0,0) →(10,2,0)
            Vector3 p = m.TransformPoint(new Vector3(1, 0, 0));
            Assert.Equal(10f, p.X, Eps);
            Assert.Equal(2f, p.Y, Eps);
            Assert.Equal(0f, p.Z, Eps);
        }

        [Fact]
        public void Matrix_Inverse_Roundtrips()
        {
            Matrix44f m = Matrix44f.FromTranslation(new Vector3(3, -2, 5)) * Matrix44f.FromRotationY(0.7f) * Matrix44f.FromScale(new Vector3(2, 2, 2));
            Matrix44f product = m * m.Inverse();
            Matrix44f id = Matrix44f.Identity;
            for (int row = 0; row < 4; row++)
            {
                for (int col = 0; col < 4; col++)
                {
                    Assert.Equal(id[row, col], product[row, col], Eps);
                }
            }
        }
    }
}
