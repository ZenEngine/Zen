using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Placement.Compile;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 名前付き・型付きデータ層(ProceduralLandscape.md §13.11): 属性表の既定(4 枚と互換)・検証(重複 / 重なり / 範囲)・
    /// 名前 → スロット / 層 index の解決(Vector2 は 2 スロット)・パネルの選択肢との対応・JSON 往復・配置グラフの名前解決。
    /// </summary>
    public sealed class TerrainAttributeTableTests
    {
        [Fact]
        public void Default_IsFourWeightsCompatibleWithLegacyPaintSlots()
        {
            TerrainAttributeTable table = TerrainAttributeTable.CreateDefault();
            Assert.Empty(table.Validate());
            Assert.Equal(new[] { "Density", "Wear", "Variation", "Custom" }, table.Attributes.Select(a => a.Name).ToArray());
            for (int slot = 0; slot < TerrainAttributeTable.PaintSlotCount; slot++)
            {
                Assert.Equal(slot, table.Attributes[slot].Slot);
                Assert.Equal(TerrainAttributeKind.Weight, table.Attributes[slot].Kind);
                Assert.Equal(table.Attributes[slot].Name, table.SlotDisplayName(slot));
            }
            Assert.True(table.TryResolveLayer("Wear", 0, out int layer));
            Assert.Equal((int)PlacementWorldDataLayer.Paint1, layer);
        }

        [Fact]
        public void Validate_RejectsDuplicateNamesOverlapsAndOutOfRange()
        {
            var table = new TerrainAttributeTable
            {
                Attributes =
                {
                    new TerrainAttribute { Name = "Density", Slot = 0 },
                    new TerrainAttribute { Name = "Density", Slot = 1 },                                   // 重複名
                    new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 1 },  // 1 は Density(2 つ目)と重なる
                    new TerrainAttribute { Name = "Far", Slot = 4 },                                       // 範囲外
                    new TerrainAttribute { Name = "Wide", Kind = TerrainAttributeKind.Vector2, Slot = 3 },  // 3+4 で範囲外
                },
            };
            List<string> errors = table.Validate();
            Assert.Contains(errors, e => e.Contains("重複"));
            Assert.Contains(errors, e => e.Contains("取り合って"));
            Assert.Equal(2, errors.Count(e => e.Contains("外です")));
        }

        [Fact]
        public void Vector2_TakesTwoSlotsAndResolvesComponents()
        {
            var table = new TerrainAttributeTable
            {
                Attributes =
                {
                    new TerrainAttribute { Name = "Density", Slot = 0 },
                    new TerrainAttribute { Name = "Ecotope", Kind = TerrainAttributeKind.Id, Slot = 1 },
                    new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 2 },
                },
            };
            Assert.Empty(table.Validate());
            Assert.True(table.TryResolveSlot("Flow", 0, out int x));
            Assert.True(table.TryResolveSlot("Flow", 1, out int y));
            Assert.Equal(2, x);
            Assert.Equal(3, y);
            Assert.Same(table.Attributes[2], table.AttributeOfSlot(3));
            Assert.Equal("Flow.y", table.SlotDisplayName(3));
            Assert.Equal("Ecotope", table.SlotDisplayName(1));
            Assert.False(table.TryResolveSlot("Missing", 0, out _));

            // パネルの選択肢 = 3 つ(Vector2 は 1 つ)。添字 ⇄ 先頭スロット。
            Assert.Equal(new[] { "Density", "Ecotope (Id)", "Flow (Vector2)" }, TerrainAttributeChoices.DisplayNames(table));
            Assert.Equal(2, TerrainAttributeChoices.SlotOfIndex(table, 2));
            Assert.Equal(2, TerrainAttributeChoices.IndexOfSlot(table, 3)); // .y も同じ属性
            Assert.Equal(0, TerrainAttributeChoices.SlotOfIndex(table, 3)); // 循環
        }

        [Fact]
        public void Json_RoundTrips()
        {
            var table = new TerrainAttributeTable
            {
                Attributes =
                {
                    new TerrainAttribute { Name = "Density", Slot = 0, Default = 128, Description = "d" },
                    new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 2, Default = 128 },
                },
            };
            string json = TerrainAttributes.Serialize(table);
            Assert.Contains("\"Vector2\"", json); // 型は名前で書く(読める・並べ替えに強い)
            TerrainAttributeTable? back = TerrainAttributes.Deserialize(json);
            Assert.NotNull(back);
            Assert.Equal(2, back!.Attributes.Count);
            Assert.Equal(TerrainAttributeKind.Vector2, back.Attributes[1].Kind);
            Assert.Equal(128, back.Attributes[0].Default);
            Assert.Null(TerrainAttributes.Deserialize("{ not json"));
        }

        [Fact]
        public void GraphCompiler_ResolvesAttributeNamesThroughTable()
        {
            var table = new TerrainAttributeTable
            {
                Attributes =
                {
                    new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 0 },
                    new TerrainAttribute { Name = "Density", Slot = 2 },
                },
            };
            var graph = new PlacementGraphAsset();
            var density = new PlacementGraphNode { Kind = PlacementNodeKind.WorldData, Attribute = "Density", Parameters = { 10.0f } };
            var flowY = new PlacementGraphNode { Kind = PlacementNodeKind.WorldData, Attribute = "Flow", Parameters = { 10.0f, 1.0f } };
            var mul = new PlacementGraphNode { Kind = PlacementNodeKind.Multiply };
            mul.Inputs.Add(new PlacementGraphLink { Pin = 0, Source = density.Id });
            mul.Inputs.Add(new PlacementGraphLink { Pin = 1, Source = flowY.Id });
            var output = new PlacementGraphNode { Kind = PlacementNodeKind.Output };
            output.Inputs.Add(new PlacementGraphLink { Pin = 0, Source = mul.Id });
            graph.Nodes.AddRange(new[] { density, flowY, mul, output });

            PlacementProgram program = PlacementGraphCompiler.Compile(graph, table);
            var layers = program.Instructions.Where(i => i.Op == PlacementOpCode.WorldData).Select(i => (int)i.Layer).OrderBy(v => v).ToArray();
            // Density → Paint2(12)、Flow.y → Paint1(11)。Parameters[0] の旧 index(10)は使われない。
            Assert.Equal(new[] { 11, 12 }, layers);

            // 表に無い名前はコンパイルエラー(黙って Paint0 に落とさない)。
            density.Attribute = "Missing";
            Assert.Throws<PlacementGraphCompileException>(() => PlacementGraphCompiler.Compile(graph, table));

            // 名前が空なら従来どおり Parameters[0] の層 index。
            density.Attribute = string.Empty;
            program = PlacementGraphCompiler.Compile(graph, table);
            Assert.Contains(program.Instructions, i => i.Op == PlacementOpCode.WorldData && i.Layer == 10);
        }
    }
}
