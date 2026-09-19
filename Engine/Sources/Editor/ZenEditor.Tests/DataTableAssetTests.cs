using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DataTable;

namespace ZenEditor.Tests
{
    /// <summary>DataTableAsset(編集表現)の往復・形の整合・型ごとの正規化。</summary>
    public class DataTableAssetTests
    {
        private static AssetSerializer MakeSerializer()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(DataTableAsset), DisplayName = "Data Table" });
            return new AssetSerializer(types);
        }

        internal static DataTableAsset MakeSample()
        {
            var asset = new DataTableAsset();
            asset.Columns.Add(new DataTableColumn { Name = "Hp", Type = DataTableColumnType.Int, Default = "0" });
            asset.Columns.Add(new DataTableColumn { Name = "Speed", Type = DataTableColumnType.Float, Default = "1" });
            asset.Columns.Add(new DataTableColumn { Name = "Label", Type = DataTableColumnType.String });
            asset.Rows.Add(new DataTableRow { Name = "Goblin", Values = { "12", "1.5", "小鬼" } });
            asset.Rows.Add(new DataTableRow { Name = "Orc", Values = { "40", "0.8", "" } });
            return asset;
        }

        [Fact]
        public void Serialize_RoundTrips_ColumnsAndRows()
        {
            AssetSerializer serializer = MakeSerializer();
            DataTableAsset asset = MakeSample();
            string path = Path.Combine(Path.GetTempPath(), "ZenDt_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var loaded = serializer.Read(path) as DataTableAsset;
                Assert.NotNull(loaded);
                Assert.Equal(3, loaded!.Columns.Count);
                Assert.Equal(DataTableColumnType.Float, loaded.Columns[1].Type);
                Assert.Equal("1", loaded.Columns[1].Default);
                Assert.Equal(2, loaded.Rows.Count);
                Assert.Equal("Goblin", loaded.Rows[0].Name);
                Assert.Equal(new[] { "12", "1.5", "小鬼" }, loaded.Rows[0].Values);
                Assert.Equal("Orc", loaded.FindRow("Orc")!.Name);
                Assert.Null(loaded.FindRow("Dragon"));
            }
            finally
            {
                File.Delete(path);
            }
        }

        [Fact]
        public void TypeId_IsDtbl()
        {
            Assert.Equal(AssetTypeId.Hash("Zen.DataTable"), AssetTypeId.Of(typeof(DataTableAsset)));
        }

        [Fact]
        public void EnsureShape_PadsAndTrimsCells()
        {
            DataTableAsset asset = MakeSample();
            asset.Rows[0].Values.RemoveAt(2);            // 不足 → 列の既定値
            asset.Rows[1].Values.Add("extra");           // 余り → 落とす
            asset.EnsureShape();
            Assert.Equal(new[] { "12", "1.5", "" }, asset.Rows[0].Values);
            Assert.Equal(3, asset.Rows[1].Values.Count);
        }

        [Theory]
        [InlineData(DataTableColumnType.Int, " 42 ", true, "42")]
        [InlineData(DataTableColumnType.Int, "4.2", false, "")]
        [InlineData(DataTableColumnType.Int, "", true, "0")]
        [InlineData(DataTableColumnType.Float, "1e3", true, "1000")]
        [InlineData(DataTableColumnType.Float, "abc", false, "")]
        [InlineData(DataTableColumnType.Bool, "True", true, "true")]
        [InlineData(DataTableColumnType.Bool, "1", true, "true")]
        [InlineData(DataTableColumnType.Bool, "yes", false, "")]
        [InlineData(DataTableColumnType.String, "  keep ", true, "keep")]
        [InlineData(DataTableColumnType.Asset, "", true, "")]
        [InlineData(DataTableColumnType.Asset, "not-an-id", false, "")]
        public void TryNormalize_ValidatesByColumnType(DataTableColumnType type, string input, bool ok, string expected)
        {
            Assert.Equal(ok, DataTableAsset.TryNormalize(type, input, out string normalized));
            Assert.Equal(expected, normalized);
        }

        [Fact]
        public void TryNormalize_Asset_RoundTripsAssetId()
        {
            AssetId id = AssetId.New();
            Assert.True(DataTableAsset.TryNormalize(DataTableColumnType.Asset, id.ToString(), out string normalized));
            Assert.Equal(id, AssetId.Parse(normalized));
        }

        [Fact]
        public void UniqueNames_AppendSuffix()
        {
            DataTableAsset asset = MakeSample();
            Assert.Equal("Goblin_1", asset.MakeUniqueRowName("Goblin"));
            Assert.Equal("Dragon", asset.MakeUniqueRowName("Dragon"));
            Assert.Equal("Row", asset.MakeUniqueRowName("  "));
            Assert.Equal("Hp_1", asset.MakeUniqueColumnName("Hp"));
        }

        [Fact]
        public void Factory_CreatesStarterColumn()
        {
            var asset = (DataTableAsset)new DataTableFactory().Create(null);
            Assert.Single(asset.Columns);
            Assert.Empty(asset.Rows);
        }

        [Fact]
        public void CloneTable_IsDeep()
        {
            DataTableAsset asset = MakeSample();
            DataTableAsset copy = asset.CloneTable();
            copy.Rows[0].Values[0] = "999";
            copy.Columns[0].Name = "Changed";
            Assert.Equal("12", asset.Rows[0].Values[0]);
            Assert.Equal("Hp", asset.Columns[0].Name);
        }
    }
}
