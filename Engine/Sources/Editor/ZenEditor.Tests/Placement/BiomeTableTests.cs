using System;
using Xunit;
using ZenEditor.Terrain;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// バイオーム表(ProceduralLandscape.md §5.1)の解決と検証。バイオーム = 空間の意味(名前 + ID)、植生セット = 何が生えるか(名前で指す)。
    /// 静的な Current を使わない(表のインスタンスだけ = 並列実行で他のテストと干渉しない)。
    /// </summary>
    public sealed class BiomeTableTests
    {
        private static TerrainAttributeTable Attributes() => new()
        {
            Attributes =
            {
                new TerrainAttribute { Name = "Density", Slot = 0 },
                new TerrainAttribute { Name = "Ecotope", Kind = TerrainAttributeKind.Id, Slot = 1 },
            },
        };

        private static TerrainBiomeTable Table() => new()
        {
            Attribute = "Ecotope",
            Biomes =
            {
                new BiomeDefinition { Name = "Forest", Id = 1 },
                new BiomeDefinition { Name = "Wetland", Id = 2 },
            },
        };

        [Fact]
        public void Resolve_NameToStorageLayerAndId()
        {
            TerrainAttributeTable attributes = Attributes();
            TerrainBiomeTable table = Table();
            Assert.Empty(table.Validate(attributes));
            Assert.Equal(new BiomeBinding(11, 2), table.Resolve("Wetland", attributes)); // Ecotope = Paint1 = 行 11
            Assert.True(table.Resolve(null, attributes).IsAny);                          // 指定なし = どこでも
            Assert.True(table.Resolve("  ", attributes).IsAny);
            // 無い名前は黙って「どこでも」に落とさない
            Assert.Throws<InvalidOperationException>(() => table.Resolve("Desert", attributes));
            // 格納属性が空 = 専用の BiomeId 層
            table.Attribute = string.Empty;
            Assert.Equal(new BiomeBinding(BiomeBinding.DedicatedLayer, 1), table.Resolve("Forest", attributes));
        }

        [Fact]
        public void Validate_RejectsBadIdsNamesAndStorage()
        {
            TerrainAttributeTable attributes = Attributes();
            TerrainBiomeTable table = Table();
            table.Biomes.Add(new BiomeDefinition { Name = "Forest", Id = 3 });   // 名前の重複
            table.Biomes.Add(new BiomeDefinition { Name = "Meadow", Id = 2 });   // ID の重複
            table.Biomes.Add(new BiomeDefinition { Name = "Void", Id = 0 });     // 0 = なし
            table.Biomes.Add(new BiomeDefinition { Name = "Any", Id = 255 });    // 255 = 予約(指定なし)
            Assert.Equal(4, table.Validate(attributes).Count);

            TerrainBiomeTable weight = Table();
            weight.Attribute = "Density"; // Weight 型には ID を入れない
            Assert.Single(weight.Validate(attributes));
            Assert.Throws<InvalidOperationException>(() => weight.Resolve("Forest", attributes));
            weight.Attribute = "Missing";
            Assert.Single(weight.Validate(attributes));
        }
    }
}
