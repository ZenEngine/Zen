using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 宣言的 bulk スロット(AssetBulkMap + BulkNames セクション)。
    /// 複数 bulk・ネストスロット・旧形式(無名)互換・スロットリネーム(alias)を固定する。
    /// </summary>
    public sealed class AssetBulkMapTests
    {
        private sealed class NestedSource
        {
            [ZnProperty] public int Width { get; set; }

            [ZnProperty] public AssetBulkData? Pixels { get; set; }
        }

        [AssetType(0x54534254u)] // 'TBST'(テスト専用)
        private sealed class MultiBulkAsset : Asset
        {
            [ZnProperty] public string Name { get; set; } = string.Empty;

            [ZnProperty] public AssetBulkData? Geometry { get; set; }

            [ZnProperty] public NestedSource? Source { get; set; }
        }

        private sealed class FakeTypeRegistry : IAssetTypeRegistry
        {
            private readonly Dictionary<uint, Type> _byWire = new();
            public void Add(Type type) => _byWire[AssetTypeKey.Of(type)] = type;

            public bool TryGetTypeByWireId(uint wireId, out Type? type)
            {
                bool ok = _byWire.TryGetValue(wireId, out Type? found);
                type = found;
                return ok;
            }

            public bool TryGetType(Type type, out AssetTypeDescriptor descriptor)
            {
                descriptor = null!;
                return false;
            }

            public void RegisterType(AssetTypeDescriptor descriptor) => throw new NotSupportedException();
            public IReadOnlyCollection<AssetTypeDescriptor> Types => Array.Empty<AssetTypeDescriptor>();
            public IEnumerable<AssetTypeDescriptor> CreatableTypes => Array.Empty<AssetTypeDescriptor>();
        }

        [Fact]
        public void SlotDiscovery_FindsDirectAndNested()
        {
            Assert.Equal(2, AssetBulkMap.SlotCount(typeof(MultiBulkAsset))); // Geometry + Source.Pixels
        }

        [Fact]
        public void MultiBulk_RoundTripsByName()
        {
            var registry = new FakeTypeRegistry();
            registry.Add(typeof(MultiBulkAsset));
            var serializer = new AssetSerializer(registry);

            string path = Path.Combine(Path.GetTempPath(), $"zn_bulkmap_{Guid.NewGuid():N}.znasset");
            try
            {
                var asset = new MultiBulkAsset
                {
                    Name = "m",
                    Geometry = new AssetBulkData(new byte[] { 1, 2, 3 }),
                    Source = new NestedSource { Width = 4, Pixels = new AssetBulkData(new byte[] { 9, 8 }) },
                };
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));

                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
                Assert.Equal(2, header.BulkChunks.Count);
                Assert.Equal(new List<string> { "Geometry", "Source.Pixels" }, header.BulkNames); // パス ordinal 順

                var loaded = Assert.IsType<MultiBulkAsset>(serializer.Read(path));
                Assert.Equal(new byte[] { 1, 2, 3 }, loaded.Geometry!.Load());
                Assert.Equal(new byte[] { 9, 8 }, loaded.Source!.Pixels!.Load());
                Assert.Equal(4, loaded.Source.Width);
            }
            finally
            {
                File.Delete(path);
            }
        }

        [AssetType(0x31534254u)] // 'TBS1'
        private sealed class SingleBulkAsset : Asset
        {
            [ZnProperty] public AssetBulkData? Geometry { get; set; }
        }

        [Fact]
        public void LegacyNamelessFile_BindsSoleSlot()
        {
            var registry = new FakeTypeRegistry();
            registry.Add(typeof(SingleBulkAsset));
            var serializer = new AssetSerializer(registry);

            // 旧形式相当: BulkNames 無しで chunk 1 個のファイルを直接組む。
            var header = new AssetFileHeader
            {
                AssetId = AssetId.New(),
                AssetTypeId = AssetTypeKey.Of(typeof(SingleBulkAsset)),
            };
            byte[] payload = new FieldTaggedSerializer().SerializeRuntime(new SingleBulkAsset());
            byte[] file = AssetFile.ToBytes(header, payload, new[] { new byte[] { 7, 7, 7 } });

            string path = Path.Combine(Path.GetTempPath(), $"zn_bulklegacy_{Guid.NewGuid():N}.znasset");
            try
            {
                File.WriteAllBytes(path, file);
                var loaded = Assert.IsType<SingleBulkAsset>(serializer.Read(path));
                Assert.Equal(new byte[] { 7, 7, 7 }, loaded.Geometry!.Load());
            }
            finally
            {
                File.Delete(path);
            }
        }

        [AssetType(0x32534254u)] // 'TBS2'
        private sealed class RenamedBulkAsset : Asset
        {
            [ZnProperty]
            [ZnPropertyAlias("Geometry")]
            public AssetBulkData? MeshData { get; set; }
        }

        [Fact]
        public void RenamedSlot_BindsViaAliasPath()
        {
            var registry = new FakeTypeRegistry();
            registry.Add(typeof(RenamedBulkAsset));
            var serializer = new AssetSerializer(registry);

            // 旧名 "Geometry" の BulkNames を持つファイル。
            var header = new AssetFileHeader
            {
                AssetId = AssetId.New(),
                AssetTypeId = AssetTypeKey.Of(typeof(RenamedBulkAsset)),
            };
            header.BulkNames.Add("Geometry");
            byte[] payload = new FieldTaggedSerializer().SerializeRuntime(new RenamedBulkAsset());
            byte[] file = AssetFile.ToBytes(header, payload, new[] { new byte[] { 5 } });

            string path = Path.Combine(Path.GetTempPath(), $"zn_bulkalias_{Guid.NewGuid():N}.znasset");
            try
            {
                File.WriteAllBytes(path, file);
                var loaded = Assert.IsType<RenamedBulkAsset>(serializer.Read(path));
                Assert.Equal(new byte[] { 5 }, loaded.MeshData!.Load());

                // 再保存は現行パスで書く(移行完了)。
                File.WriteAllBytes(path, serializer.Write(loaded, AssetId.New(), editorMetadata: null));
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader resaved));
                Assert.Equal(new List<string> { "MeshData" }, resaved.BulkNames);
            }
            finally
            {
                File.Delete(path);
            }
        }
    }
}
