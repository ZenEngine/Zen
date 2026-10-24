using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Field の手描きの CPU 適用(Docs/Design/TerrainFields.md §3.3): 行 = 目標 + 強さ、ストロークは over 合成(下に依らず 1 組に畳める)、
    /// 「消す」= 0 で上書き(下が変わっても 0)、「修正を消す」= 強さを下げて下に戻す。重みは高さブラシと同じ式、触ったセクタ、
    /// ノード(LOD0 スライス / LOD1 の 2:1 間引き)の切り出し、祖先ノードの列挙。
    /// </summary>
    public sealed class TerrainPaintBrushTests
    {
        private const int Side = 513; // 2×2 セクタ(256 m)
        private const int Center = 60 * Side + 100;
        private static readonly TerrainPaintStamp[] CenterStamp = { new(100 * 0.5f, 60 * 0.5f, 1.0f) };

        private sealed class Row
        {
            public readonly byte[] Target;
            public readonly byte[] Strength = new byte[Side * Side];
            public readonly int Components;
            public TerrainPaintStamp? Previous;

            public Row(int components = 1)
            {
                Components = components;
                Target = new byte[Side * Side * components];
            }

            public HashSet<int> Paint(TerrainPaintBrushParams brush, IReadOnlyList<TerrainPaintStamp> stamps, bool restore = false,
                byte[]? startStrength = null, float originX = 0.0f, float originZ = 0.0f)
            {
                TerrainPaintStamp? previous = Previous;
                HashSet<int> touched = TerrainPaintBrush.ApplyToPaintRow(Target, Strength, Components, Side, Side, originX, originZ, 0.5f,
                    brush, restore, stamps, startStrength, ref previous);
                Previous = previous;
                return touched;
            }

            /// <summary>下(一様な値)の上に行を合成した結果の 1 テクセル。</summary>
            public int Result(int index, byte below, bool idKind = false, int component = 0)
            {
                var belowPlanes = new byte[Target.Length];
                Array.Fill(belowPlanes, below);
                var result = new byte[Target.Length];
                TerrainPaintBrush.ComposePaintRow(belowPlanes, Target, Strength, Components, idKind, result);
                return result[component * Side * Side + index];
            }
        }

        [Fact]
        public void Weight_IsOneInsideHardnessAndZeroOutsideRadius()
        {
            Assert.Equal(1.0f, TerrainPaintBrush.Weight(0.0f, 8.0f, 0.5f));
            Assert.Equal(1.0f, TerrainPaintBrush.Weight(3.9f * 3.9f, 8.0f, 0.5f));
            Assert.Equal(0.0f, TerrainPaintBrush.Weight(8.0f * 8.0f, 8.0f, 0.5f));
            float mid = TerrainPaintBrush.Weight(6.0f * 6.0f, 8.0f, 0.5f);
            Assert.True(mid > 0.0f && mid < 1.0f, $"mid={mid}");
        }

        /// <summary>塗る = 値へ上書き(強さが増える)。結果は下の値に依らない形で畳まれ、消す = 0 で上書き。外側は強さ 0 = 下のまま。</summary>
        [Fact]
        public void Paint_OverwritesTowardValue_AndEraseIsOverwriteWithZero()
        {
            var row = new Row();
            var brush = new TerrainPaintBrushParams(Radius: 4.0f, Hardness: 0.5f, Strength: 0.5f, Subtract: false);
            // 原点 (100, 0, 200)・テクセル 0.5 m。スタンプ = テクセル (100, 60) のワールド位置。
            var stamps = new[] { new TerrainPaintStamp(100.0f + 100 * 0.5f, 200.0f + 60 * 0.5f, 1.0f) };
            HashSet<int> touched = row.Paint(brush, stamps, originX: 100.0f, originZ: 200.0f);
            Assert.Equal(new[] { 0 }, touched.OrderBy(v => v).ToArray()); // セクタ (0,0) だけ
            Assert.Equal(128, row.Strength[Center]);  // 強さ 0.5
            Assert.Equal(255, row.Target[Center]);
            Assert.Equal(128, row.Result(Center, below: 0));
            Assert.Equal(228, row.Result(Center, below: 200)); // 200 × 0.5 + 255 × 0.5
            Assert.Equal(128, row.Strength[60 * Side + 103]);  // 1.5 m = 硬さの内側
            Assert.Equal(0, row.Strength[60 * Side + 110]);    // 5 m > 半径 = 描いていない
            Assert.Equal(200, row.Result(60 * Side + 110, below: 200));

            row.Paint(brush, stamps, originX: 100.0f, originZ: 200.0f); // 2 回目: 強さ 0.5 + 0.5 × 0.5 = 0.75
            Assert.InRange(row.Strength[Center], 191, 192); // 191.5 の丸め

            row.Paint(brush with { Subtract = true, Strength = 1.0f }, stamps, originX: 100.0f, originZ: 200.0f);
            Assert.Equal(255, row.Strength[Center]);
            Assert.Equal(0, row.Result(Center, below: 0));
            Assert.Equal(0, row.Result(Center, below: 255)); // 下が何でも 0 = 「ここには出さない」
        }

        /// <summary>over 合成: 2 回のスタンプを 1 組 (目標, 強さ) に畳んだ結果 == 下の値へ 1 回ずつ上書きした結果(丸め ±2)。</summary>
        [Fact]
        public void Paint_TwoStrokesFoldIntoOneRow_MatchesSequentialOverwrite()
        {
            var row = new Row();
            row.Paint(new TerrainPaintBrushParams(4.0f, 1.0f, 0.4f, false, Value: 200), CenterStamp);
            row.Paint(new TerrainPaintBrushParams(4.0f, 1.0f, 0.3f, false, Value: 30), CenterStamp);
            foreach (int below in new[] { 0, 90, 255 })
            {
                double sequential = (below * 0.6 + 200 * 0.4) * 0.7 + 30 * 0.3;
                Assert.InRange(row.Result(Center, (byte)below), sequential - 2, sequential + 2);
            }
        }

        /// <summary>修正を消す = 強さを下げる(目標はそのまま)= 下の結果が戻る。</summary>
        [Fact]
        public void Restore_LowersStrength_AndBringsBackTheResultBelow()
        {
            var row = new Row();
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, true); // 0 で上書き(消す)
            row.Paint(brush, CenterStamp);
            Assert.Equal(0, row.Result(Center, below: 200));
            row.Paint(brush with { Strength = 0.5f }, CenterStamp, restore: true);
            Assert.Equal(128, row.Strength[Center]);
            Assert.Equal(100, row.Result(Center, below: 200)); // 200 × (1 − 0.5)
            row.Paint(brush, CenterStamp, restore: true);
            Assert.Equal(0, row.Strength[Center]);
            Assert.Equal(200, row.Result(Center, below: 200)); // 完全に下へ戻る
        }

        /// <summary>Id(§13.11): 重み × 筆圧 ≥ 0.5 のテクセルに (値, 強さ 255)(混ざらない)。修正を消す = 強さ 0。</summary>
        [Fact]
        public void Paint_IdKind_SetsValueWithHardEdge_AndRestoreClears()
        {
            var row = new Row();
            var brush = new TerrainPaintBrushParams(4.0f, 0.5f, 0.1f, false, TerrainAttributeKind.Id, Value: 42);
            row.Paint(brush, CenterStamp);
            Assert.Equal(42, row.Result(Center, below: 7, idKind: true));              // 強さに関係なく値そのもの
            Assert.Equal(42, row.Result(60 * Side + 103, below: 7, idKind: true));     // 硬さの内側
            Assert.Equal(7, row.Result(60 * Side + 107, below: 7, idKind: true));      // 3.5 m: 重み < 0.5 = 置かない
            row.Paint(brush, CenterStamp, restore: true);
            Assert.Equal(7, row.Result(Center, below: 7, idKind: true));
        }

        /// <summary>Vector2(§13.11): ストロークの向き(前のスタンプ → このスタンプ)が目標(128 中心)。最初のスタンプは向きが無い。</summary>
        [Fact]
        public void Paint_Vector2_WritesStrokeDirection()
        {
            var row = new Row(components: 2);
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, TerrainAttributeKind.Vector2);
            var stamps = new[] { new TerrainPaintStamp(100 * 0.5f, 60 * 0.5f, 1.0f), new TerrainPaintStamp(104 * 0.5f, 60 * 0.5f, 1.0f) };
            HashSet<int> touched = row.Paint(brush, stamps);
            Assert.NotNull(row.Previous);
            Assert.Equal(new[] { 0 }, touched.OrderBy(v => v).ToArray());
            int at = 60 * Side + 104;
            Assert.Equal(255, row.Result(at, below: 128, component: 0)); // 128 + 127 × 1
            Assert.Equal(128, row.Result(at, below: 128, component: 1)); // z 成分 0
            Assert.Equal(0, row.Strength[60 * Side + 90]);               // 1 つ目のスタンプの場所は塗られない
            // 次のバッチ: −Z へ動く → y 成分が 1(= 128 − 127)。前のスタンプはバッチをまたいで引き継ぐ。
            row.Paint(brush, new[] { new TerrainPaintStamp(104 * 0.5f, 52 * 0.5f, 1.0f) });
            Assert.Equal(1, row.Result(52 * Side + 104, below: 128, component: 1));
            Assert.Equal(128, row.Result(52 * Side + 104, below: 128, component: 0));
        }

        [Fact]
        public void Paint_TouchedSectorsIncludeSharedBoundaryNeighbour()
        {
            var row = new Row();
            // テクセル x = 258(セクタ 1 の内側 1 m)。半径 2 m = 4 テクセル → x0 = 254 はセクタ 0 にも属する。
            HashSet<int> touched = row.Paint(new TerrainPaintBrushParams(2.0f, 0.5f, 1.0f, false), new[] { new TerrainPaintStamp(258 * 0.5f, 10 * 0.5f, 1.0f) });
            Assert.Equal(new[] { 0, 1 }, touched.OrderBy(v => v).ToArray());
            Assert.Equal(255, row.Strength[10 * Side + 258]);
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
        public void Paint_AlphaMaskShapeMasksHalfAndRotates()
        {
            var maskData = new byte[16 * 16];
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++)
                    maskData[y * 16 + x] = (byte)(x < 8 ? 0 : 255);
            var mask = new TerrainBrushMaskImage(maskData, 16, 16);
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 1.0f, false, Shape: TerrainBrushShape.Alpha, Mask: mask);
            var row = new Row();
            row.Paint(brush, CenterStamp);
            Assert.Equal(0, row.Strength[60 * Side + 96]);     // 2 m 左 = マスクの左半分
            Assert.Equal(255, row.Strength[60 * Side + 104]);  // 2 m 右 = 右半分
            Assert.Equal(0, row.Strength[60 * Side + 110]);    // 半径の外

            var rotated = new Row();
            rotated.Paint(brush with { MaskRotation = MathF.PI }, CenterStamp);
            Assert.Equal(255, rotated.Strength[60 * Side + 96]);
            Assert.Equal(0, rotated.Strength[60 * Side + 104]);
            var circle = new Row(); // Circle ならマスクは無視される
            circle.Paint(brush with { Shape = TerrainBrushShape.Circle }, CenterStamp);
            Assert.Equal(255, circle.Strength[60 * Side + 96]);
        }

        /// <summary>§13.13 形 = Pattern: マスクをワールドに周期 4 m で敷き詰める(スタンプ位置に依らず、x の周期で 0/255 が並ぶ)。</summary>
        [Fact]
        public void Paint_PatternShapeTilesMaskInWorld()
        {
            var maskData = new byte[4 * 4];
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++)
                    maskData[y * 4 + x] = (byte)(x < 2 ? 0 : 255);
            var row = new Row();
            row.Paint(new TerrainPaintBrushParams(6.0f, 1.0f, 1.0f, false, Shape: TerrainBrushShape.Pattern,
                Mask: new TerrainBrushMaskImage(maskData, 4, 4), PatternScale: 4.0f), CenterStamp);
            // ワールド x = 48..52 m の 4 m 周期: u = frac(x/4)。x = 48.0 (テクセル 96) → u = 0 → 0、x = 51.0 (テクセル 102) → u = 0.75 → 255。
            Assert.Equal(0, row.Strength[60 * Side + 96]);
            Assert.Equal(255, row.Strength[60 * Side + 102]);
            Assert.Equal(0, row.Strength[60 * Side + 104]); // x = 52 → u = 0
        }

        /// <summary>§13.13 蓄積上限: 強さをストローク開始 + Buildup に収める(同じ場所の連打で強め続けない)。0 = 無制限。</summary>
        [Fact]
        public void Paint_BuildupLimitsStrengthFromStrokeStart()
        {
            var row = new Row();
            byte[] start = (byte[])row.Strength.Clone();
            var brush = new TerrainPaintBrushParams(4.0f, 1.0f, 0.5f, false, Buildup: 0.2f); // 上限 0.2 = 51
            row.Paint(brush, CenterStamp, startStrength: start);
            Assert.Equal(51, row.Strength[Center]);
            row.Paint(brush, CenterStamp, startStrength: start);
            Assert.Equal(51, row.Strength[Center]); // 2 回目も基準は開始値
            Assert.Equal(255, row.Target[Center]);
            row.Paint(brush with { Buildup = 0.0f, Strength = 1.0f }, CenterStamp, startStrength: start);
            Assert.Equal(255, row.Strength[Center]);
        }
    }
}
