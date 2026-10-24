using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DataTable;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>行構造体(ZnStruct)→ 列定義の写し: 型対応・写せないフィールドの除外・既定値・候補の絞り込み・factory への流し込み。</summary>
    public class DataTableRowStructBindingTests
    {
        private static TypeRegistry MakeRegistry()
        {
            var mode = new ZnEnum
            {
                Id = "Mode", Name = "Mode",
                Entries = new[] { new ZnEnumEntry { Name = "Slow", Value = 0 }, new ZnEnumEntry { Name = "Fast", Value = 1 } },
            };
            var vec = new ZnStruct
            {
                Id = "Vector3f", Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                },
            };
            var enemy = new ZnStruct
            {
                Id = "EnemyRow", Name = "EnemyRow",
                Fields = new[]
                {
                    new Property { Name = "_hp", Type = ZnTypeRef.Int, Default = new ScalarValue(100L) },
                    new Property { Name = "_speed", Type = ZnTypeRef.Float, Default = new ScalarValue(1.5f) },
                    new Property { Name = "_boss", Type = ZnTypeRef.Bool, Default = new ScalarValue(true) },
                    new Property { Name = "_label", Type = ZnTypeRef.String },
                    new Property { Name = "_mode", Type = ZnTypeRef.Enum("Mode"), Default = new EnumValue(1) },
                    new Property { Name = "_mesh", Type = ZnTypeRef.ResourceRef(new AssetTypeId(0x4D455348)) },
                    new Property { Name = "_offset", Type = ZnTypeRef.Struct("Vector3f") },  // 入れ子 → 除外
                    new Property { Name = "_cache", Type = ZnTypeRef.Int, Flags = PropertyFlags.Transient }, // 一時 → 除外
                },
            };
            var nested = new ZnStruct
            {
                Id = "OnlyNested", Name = "OnlyNested",
                Fields = new[] { new Property { Name = "_v", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            return new TypeRegistry("test", new ZnType[] { mode, vec, enemy, nested });
        }

        [Fact]
        public void ColumnsFrom_MapsFieldKinds_AndSkipsUnsupported()
        {
            TypeRegistry reg = MakeRegistry();
            List<DataTableColumn> cols = DataTableRowStructBinding.ColumnsFrom(reg.FindStruct("EnemyRow")!, reg);
            Assert.Equal(new[] { "_hp", "_speed", "_boss", "_label", "_mode", "_mesh" }, cols.Select(c => c.Name));
            Assert.Equal(new[]
            {
                DataTableColumnType.Int, DataTableColumnType.Float, DataTableColumnType.Bool,
                DataTableColumnType.String, DataTableColumnType.String, DataTableColumnType.Asset,
            }, cols.Select(c => c.Type));
            Assert.Equal("100", cols[0].Default);
            Assert.Equal("1.5", cols[1].Default);
            Assert.Equal("true", cols[2].Default);
            Assert.Equal("", cols[3].Default);
            Assert.Equal("Fast", cols[4].Default);   // enum 既定は項目名
            Assert.Equal("", cols[5].Default);
        }

        [Fact]
        public void Candidates_ExcludeStructsWithoutMappableFields()
        {
            TypeRegistry reg = MakeRegistry();
            Assert.Equal(new[] { "EnemyRow", "Vector3f" }, DataTableRowStructBinding.Candidates(reg).Select(s => s.Name));
        }

        [Fact]
        public void Factory_UsesOptions_AndLocksSchema()
        {
            TypeRegistry reg = MakeRegistry();
            var factory = new DataTableFactory();
            var options = (DataTableCreateOptions)factory.CreateDefaultOptions()!;
            options.RowStruct = "EnemyRow";
            options.Columns.AddRange(DataTableRowStructBinding.ColumnsFrom(reg.FindStruct("EnemyRow")!, reg));

            var asset = (DataTableAsset)factory.Create(options);
            Assert.True(asset.IsBoundToStruct);
            Assert.Equal("EnemyRow", asset.RowStruct);
            Assert.Equal(6, asset.Columns.Count);

            var free = (DataTableAsset)factory.Create(factory.CreateDefaultOptions());
            Assert.False(free.IsBoundToStruct);
            Assert.Single(free.Columns); // 既定の "Value"
        }

        [Fact]
        public void RowStruct_RoundTrips()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(DataTableAsset), DisplayName = "Data Table" });
            var serializer = new AssetSerializer(types);
            var asset = new DataTableAsset { RowStruct = "EnemyRow" };
            asset.Columns.Add(new DataTableColumn { Name = "_hp", Type = DataTableColumnType.Int });
            string path = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenDtRs_" + System.Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                System.IO.File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var loaded = (DataTableAsset)serializer.Read(path)!;
                Assert.Equal("EnemyRow", loaded.RowStruct);
            }
            finally
            {
                System.IO.File.Delete(path);
            }
        }
    }
}
