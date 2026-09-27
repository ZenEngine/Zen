using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// WorldData ペイントの CPU 適用(ProceduralLandscape.md §13.5): 重みは高さブラシと同じ式、足す/引く、飽和、触ったセクタ、
    /// ノード(LOD0 スライス / LOD1 の 2:1 間引き)の切り出し、祖先ノードの列挙。
    /// </summary>
    public sealed class TerrainPaintBrushTests
    {
        private const int Side = 513; // 2×2 セクタ(256 m)

        [Fact]
        public void Weight_IsOneInsideHardnessAndZeroOutsideRadius()
        {
            Assert.Equal(1.0f, TerrainPaintBrush.Weight(0.0f, 8.0f, 0.5f));
            Assert.Equal(1.0f, TerrainPaintBrush.Weight(3.9f * 3.9f, 8.0f, 0.5f));
            Assert.Equal(0.0f, TerrainPaintBrush.Weight(8.0f * 8.0f, 8.0f, 0.5f));
            float mid = TerrainPaintBrush.Weight(6.0f * 6.0f, 8.0f, 0.5f);
            Assert.True(mid > 0.0f && mid < 1.0f, $"mid={mid}");
        }

        [Fact]
        public void Apply_AddsAtCenterAndLeavesOutsideUntouched_ThenSubtracts()
        {
            var field = new byte[Side * Side];
            var brush = new TerrainPaintBrushParams(Radius: 4.0f, Hardness: 0.5f, Strength: 0.5f, Subtract: false);
            // 原点 (100, 0, 200)・テクセル 0.5 m。スタンプ = テクセル (100, 60) のワールド位置。
            var stamps = new[] { new TerrainPaintStamp(100.0f + 100 * 0.5f, 200.0f + 60 * 0.5f, 1.0f) };
            HashSet<int> touched = TerrainPaintBrush.Apply(field, Side, Side, 100.0f, 200.0f, 0.5f, brush, stamps);

            Assert.Equal(128, field[60 * Side + 100]);   // 0.5 × 255 = 127.5 → 128
            Assert.Equal(128, field[60 * Side + 103]);   // 1.5 m = 硬さの内側(半径 4 × 0.5 = 2 m)
            Assert.Equal(0, field[60 * Side + 110]);     // 5 m > 半径
            Assert.Equal(0, field[0]);
            Assert.Equal(new[] { 0 }, touched.OrderBy(v => v).ToArray()); // セクタ (0,0) だけ

            // 2 回目 = 足し算(飽和は 255)。
            TerrainPaintBrush.Apply(field, Side, Side, 100.0f, 200.0f, 0.5f, brush, stamps);
            Assert.Equal(255, field[60 * Side + 100]);
            // 引く。
            var sub = brush with { Subtract = true, Strength = 1.0f };
            TerrainPaintBrush.Apply(field, Side, Side, 100.0f, 200.0f, 0.5f, sub, stamps);
            Assert.Equal(0, field[60 * Side + 100]);
        }

        /// <summary>Id 属性(§13.11): 重み × 筆圧 ≥ 0.5 のテクセルに値を置く(混ざらない)。Shift(Subtract)で 0 に戻す。</summary>
        [Fact]
        public void Apply_IdKind_SetsValueWithHardEdgeAndSubtractClears()
        {
            var field = new byte[Side * Side];
            Array.Fill(field, (byte)7);
            var brush = new TerrainPaintBrushParams(4.0f, 0.5f, 0.1f, false, TerrainAttributeKind.Id, Value: 42);
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f) };
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps);
            Assert.Equal(42, field[60 * Side + 100]);   // 中心: 強さに関係なく値そのもの
            Assert.Equal(42, field[60 * Side + 103]);   // 硬さの内側
            Assert.Equal(7, field[60 * Side + 107]);    // 3.5 m: 重み < 0.5 = 置かない(縁は硬い)
            Assert.Equal(7, field[60 * Side + 110]);    // 半径の外
            var erase = brush with { Subtract = true };
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, erase, stamps);
            Assert.Equal(0, field[60 * Side + 100]);
        }

        /// <summary>Vector2 属性(§13.11): ストロークの向き(前のスタンプ → このスタンプ)を RG8(128 中心)へ寄せる。最初のスタンプは向きが無い。</summary>
        [Fact]
        public void ApplyVector2_PaintsStrokeDirection()
        {
            var fx = new byte[Side * Side];
            var fy = new byte[Side * Side];
            Array.Fill(fx, (byte)128);
            Array.Fill(fy, (byte)128);
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, TerrainAttributeKind.Vector2);
            TerrainPaintStamp? previous = null;
            // +X へ動く 2 スタンプ。1 つ目は向きが無いので塗らない、2 つ目は (1, 0) を塗る。
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f), new TerrainPaintStamp(104 * 0.5f, 60 * 0.5f, 1.0f) };
            HashSet<int> touched = TerrainPaintBrush.ApplyVector2(fx, fy, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps, ref previous);
            Assert.NotNull(previous);
            Assert.Equal(new[] { 0 }, touched.OrderBy(v => v).ToArray());
            Assert.Equal(255, fx[60 * Side + 104]);     // 128 + 127 × 1
            Assert.Equal(128, fy[60 * Side + 104]);     // z 成分 0
            Assert.Equal(128, fx[60 * Side + 90]);      // 1 つ目のスタンプの場所(2 つ目の半径 4 m = 8 テクセルの外)は塗られない
            // 次のバッチ: −Z へ動く → y 成分が 1(= 128 − 127)。前のスタンプはバッチをまたいで引き継ぐ。
            var next = new[] { new TerrainPaintStamp(104 * 0.5f, 52 * 0.5f, 1.0f) };
            TerrainPaintBrush.ApplyVector2(fx, fy, Side, Side, 0.0f, 0.0f, 0.5f, brush, next, ref previous);
            Assert.Equal(1, fy[52 * Side + 104]);
            Assert.Equal(128, fx[52 * Side + 104]);
        }

        [Fact]
        public void Apply_TouchedSectorsIncludeSharedBoundaryNeighbour()
        {
            var field = new byte[Side * Side];
            var brush = new TerrainPaintBrushParams(2.0f, 0.5f, 1.0f, false);
            // テクセル x = 258(セクタ 1 の内側 1 m)。半径 2 m = 4 テクセル → x0 = 254 はセクタ 0 にも属する。
            var stamps = new[] { new TerrainPaintStamp(258 * 0.5f, 10 * 0.5f, 1.0f) };
            HashSet<int> touched = TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps);
            Assert.Equal(new[] { 0, 1 }, touched.OrderBy(v => v).ToArray());
            Assert.Equal(255, field[10 * Side + 258]);
        }

        [Fact]
        public void BuildNodeTexture_SlicesLod0AndDecimatesLod1()
        {
            var field = new byte[Side * Side];
            for (int z = 0; z < Side; z++)
            {
                for (int x = 0; x < Side; x++)
                {
                    field[z * Side + x] = (byte)((x + z) & 0xFF);
                }
            }
            byte[] lod0 = TerrainPaintBrush.BuildNodeTexture(field, Side, Side, 0, 1, 0);
            Assert.Equal(257 * 257, lod0.Length);
            Assert.Equal(field[0 * Side + 256], lod0[0]);          // セクタ (1,0) の左上 = 場の x = 256
            Assert.Equal(field[5 * Side + 300], lod0[5 * 257 + 44]);
            byte[] lod1 = TerrainPaintBrush.BuildNodeTexture(field, Side, Side, 1, 0, 0);
            Assert.Equal(field[0], lod1[0]);
            Assert.Equal(field[2 * Side + 2], lod1[1 * 257 + 1]);  // 親 (1,1) = 子 (2,2)
            Assert.Equal(field[512 * Side + 512], lod1[256 * 257 + 256]);
            // 場の外は 0(LOD2 のノード (0,0) は 1024 m ぶん = 場より広い)。
            byte[] lod2 = TerrainPaintBrush.BuildNodeTexture(field, Side, Side, 2, 0, 0);
            Assert.Equal(field[4 * Side + 4], lod2[1 * 257 + 1]);
            Assert.Equal(0, lod2[200 * 257 + 200]);
        }

        [Fact]
        public void AffectedNodes_ListsSectorAndAncestorsOnce()
        {
            List<(int Lod, int GridX, int GridZ)> nodes = TerrainPaintBrush.AffectedNodes(new[] { 0, 1 }, sectorsX: 2, lodCount: 3);
            Assert.Contains((0, 0, 0), nodes);
            Assert.Contains((0, 1, 0), nodes);
            Assert.Contains((1, 0, 0), nodes);
            Assert.Contains((2, 0, 0), nodes);
            Assert.Equal(4, nodes.Count); // 祖先は 1 回だけ
            Assert.Equal(2, TerrainPaintBrush.SectorsFor(Side));
            Assert.Equal(1, TerrainPaintBrush.SectorsFor(257));
        }

        /// <summary>§13.13 フォールオフ: 内周 1 / 外周 0 は共通、中間の落ち方が種類で変わる(Linear = 1 − s、Spherical > Linear > Tip)。</summary>
        [Fact]
        public void Weight_FalloffKindsOrderAtMidpoint()
        {
            const float r = 8.0f, h = 0.0f;
            float s = 0.5f;
            float d2 = (s * r) * (s * r);
            foreach (TerrainBrushFalloff f in Enum.GetValues<TerrainBrushFalloff>())
            {
                Assert.Equal(1.0f, TerrainPaintBrush.Weight(0.0f, r, h, f));
                Assert.Equal(0.0f, TerrainPaintBrush.Weight(r * r, r, h, f));
            }
            float linear = TerrainPaintBrush.Weight(d2, r, h, TerrainBrushFalloff.Linear);
            float spherical = TerrainPaintBrush.Weight(d2, r, h, TerrainBrushFalloff.Spherical);
            float tip = TerrainPaintBrush.Weight(d2, r, h, TerrainBrushFalloff.Tip);
            float smooth = TerrainPaintBrush.Weight(d2, r, h, TerrainBrushFalloff.Smooth);
            Assert.Equal(0.5f, linear, 3);
            Assert.Equal(MathF.Sqrt(0.75f), spherical, 3);
            Assert.Equal(1.0f - MathF.Sqrt(0.75f), tip, 3);
            Assert.True(spherical > linear && linear > tip, $"spherical={spherical} linear={linear} tip={tip}");
            Assert.Equal(TerrainPaintBrush.Weight(d2, r, h), smooth); // 3 引数版 = Smooth
        }

        /// <summary>§13.13 形 = Alpha: マスクの左半分 0 / 右半分 255 → スタンプの左側は塗られず右側は塗られる。回転 180° で左右が入れ替わる。</summary>
        [Fact]
        public void Apply_AlphaMaskShapeMasksHalfAndRotates()
        {
            var maskData = new byte[16 * 16];
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++)
                    maskData[y * 16 + x] = (byte)(x < 8 ? 0 : 255);
            var mask = new TerrainBrushMaskImage(maskData, 16, 16);
            var field = new byte[Side * Side];
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Shape: TerrainBrushShape.Alpha, Mask: mask);
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f) };
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps);
            Assert.Equal(0, field[60 * Side + 96]);     // 2 m 左 = マスクの左半分
            Assert.Equal(255, field[60 * Side + 104]);  // 2 m 右 = 右半分
            Assert.Equal(0, field[60 * Side + 110]);    // 半径の外

            var rotated = new byte[Side * Side];
            TerrainPaintBrush.Apply(rotated, Side, Side, 0.0f, 0.0f, 0.5f, brush with { MaskRotation = MathF.PI }, stamps);
            Assert.Equal(255, rotated[60 * Side + 96]);
            Assert.Equal(0, rotated[60 * Side + 104]);
            // Circle ならマスクは無視される。
            var circle = new byte[Side * Side];
            TerrainPaintBrush.Apply(circle, Side, Side, 0.0f, 0.0f, 0.5f, brush with { Shape = TerrainBrushShape.Circle }, stamps);
            Assert.Equal(255, circle[60 * Side + 96]);
        }

        /// <summary>§13.13 形 = Pattern: マスクをワールドに周期 4 m で敷き詰める(スタンプ位置に依らず、x の周期で 0/255 が並ぶ)。</summary>
        [Fact]
        public void Apply_PatternShapeTilesMaskInWorld()
        {
            var maskData = new byte[4 * 4];
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++)
                    maskData[y * 4 + x] = (byte)(x < 2 ? 0 : 255);
            var mask = new TerrainBrushMaskImage(maskData, 4, 4);
            var field = new byte[Side * Side];
            var brush = new TerrainPaintBrushParams(6.0f, 1.0f, 1.0f, false, Shape: TerrainBrushShape.Pattern, Mask: mask, PatternScale: 4.0f);
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f) };
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps);
            // ワールド x = 48..52 m の 4 m 周期: u = frac(x/4)。x = 48.0 (テクセル 96) → u = 0 → 0、x = 51.0 (テクセル 102) → u = 0.75 → 255。
            Assert.Equal(0, field[60 * Side + 96]);
            Assert.Equal(255, field[60 * Side + 102]);
            Assert.Equal(0, field[60 * Side + 104]); // x = 52 → u = 0
        }

        /// <summary>§13.13 塗り方: Set は「塗る値」へ寄せ、Max は上げるだけ、Min は下げるだけ。</summary>
        [Fact]
        public void Apply_BlendSetMaxMin()
        {
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f) };
            int center = 60 * Side + 100;
            var set = new byte[Side * Side];
            Array.Fill(set, (byte)200);
            TerrainPaintBrush.Apply(set, Side, Side, 0.0f, 0.0f, 0.5f,
                new TerrainPaintBrushParams(4.0f, 1.0f, 0.5f, false, Value: 100, Blend: TerrainPaintBlend.Set), stamps);
            Assert.Equal(150, set[center]); // 200 + (100 − 200) × 0.5

            var max = new byte[Side * Side];
            Array.Fill(max, (byte)200);
            TerrainPaintBrush.Apply(max, Side, Side, 0.0f, 0.0f, 0.5f,
                new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Value: 100, Blend: TerrainPaintBlend.Max), stamps);
            Assert.Equal(200, max[center]); // 100 < 200 なので動かない
            Array.Fill(max, (byte)50);
            TerrainPaintBrush.Apply(max, Side, Side, 0.0f, 0.0f, 0.5f,
                new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Value: 100, Blend: TerrainPaintBlend.Max), stamps);
            Assert.Equal(100, max[center]);

            var min = new byte[Side * Side];
            Array.Fill(min, (byte)50);
            TerrainPaintBrush.Apply(min, Side, Side, 0.0f, 0.0f, 0.5f,
                new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Value: 100, Blend: TerrainPaintBlend.Min), stamps);
            Assert.Equal(50, min[center]);
            Array.Fill(min, (byte)200);
            TerrainPaintBrush.Apply(min, Side, Side, 0.0f, 0.0f, 0.5f,
                new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Value: 100, Blend: TerrainPaintBlend.Min), stamps);
            Assert.Equal(100, min[center]);
        }

        /// <summary>§13.13 蓄積上限: ストローク開始値 ± Buildup·255 に収まる(同じ場所の連打で足し続けない)。基準は strokeStart。</summary>
        [Fact]
        public void Apply_BuildupLimitsChangeFromStrokeStart()
        {
            var field = new byte[Side * Side];
            Array.Fill(field, (byte)100);
            byte[] start = (byte[])field.Clone();
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 0.5f, false, Buildup: 0.2f); // 上限 51
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f) };
            int center = 60 * Side + 100;
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps, start);
            Assert.Equal(151, field[center]); // 100 + 128 → 上限 151
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush, stamps, start);
            Assert.Equal(151, field[center]); // 2 回目も基準は開始値
            // 引くときも同じ上限(下向き)。
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush with { Subtract = true, Strength = 1.0f }, stamps, start);
            Assert.Equal(49, field[center]);
            // 上限 0 = 無制限。
            TerrainPaintBrush.Apply(field, Side, Side, 0.0f, 0.0f, 0.5f, brush with { Buildup = 0.0f, Strength = 1.0f }, stamps, start);
            Assert.Equal(255, field[center]);
        }
    }
}
