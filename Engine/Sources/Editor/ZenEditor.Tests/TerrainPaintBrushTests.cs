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
    }
}
