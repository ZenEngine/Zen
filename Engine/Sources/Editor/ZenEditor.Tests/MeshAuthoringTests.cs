using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// StaticMesh/SkinnedMesh オーサリング移行の不変条件:
    ///  - アセット(C#)がマテリアル slot / skeleton を所有し、ImportMap は Visitor 機械生成
    ///  - geometry(不透明 blob)は bulk[0] として往復する(resave 経路含む)
    ///  - 再 import マージは ImportedName で割当を保持し、slotMap が永続 index を正しく指す
    /// </summary>
    public sealed class MeshAuthoringTests : IDisposable
    {
        private readonly string _root;
        private readonly AssetSerializer _serializer;

        public MeshAuthoringTests()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(StaticMeshAsset), DisplayName = "Static Mesh" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(SkinnedMeshAsset), DisplayName = "Skinned Mesh" });
            _serializer = new AssetSerializer(types);
            _root = Path.Combine(Path.GetTempPath(), "zen-meshauth-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private static readonly byte[] FakeGeometry = { 0x5A, 0x4D, 0x47, 0x49, 1, 0, 1, 0, 0xAA, 0xBB };

        private static StaticMeshAsset MakeStatic(AssetId wall, AssetId roof) => new()
        {
            Name = "house",
            Materials =
            {
                new StaticMaterialSlot { ImportedName = "Wall", Material = new HardAssetId<Material.MaterialAsset>(wall) },
                new StaticMaterialSlot { ImportedName = "Roof", Material = new HardAssetId<Material.MaterialAsset>(roof) },
            },
            ImportedMaterialSlotMap = { 0, 1 },
            Geometry = new AssetBulkData(FakeGeometry),
        };

        [Fact]
        public void StaticMesh_RoundTrips_WithGeometryBulk_AndMachineGeneratedImports()
        {
            AssetId wall = AssetId.New();
            AssetId roof = AssetId.New();
            AssetId id = AssetId.New();
            string path = Path.Combine(_root, "house.znasset");
            File.WriteAllBytes(path, _serializer.Write(MakeStatic(wall, roof), id, editorMetadata: null));

            // ImportMap = Visitor 機械生成(StaticMaterialSlot.Material から Hard)。
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Contains(header.Imports, import => import.Id == wall && import.Kind == AssetRefKind.Hard);
            Assert.Contains(header.Imports, import => import.Id == roof && import.Kind == AssetRefKind.Hard);
            Assert.Single(header.BulkChunks); // geometry blob = bulk[0]

            var restored = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            Assert.Equal("Wall", restored.Materials[0].ImportedName);
            Assert.Equal(wall, restored.Materials[0].Material.Value);
            Assert.Equal(new List<uint> { 0, 1 }, restored.ImportedMaterialSlotMap);
            Assert.Equal(FakeGeometry, restored.Geometry!.Load()); // 遅延 bulk が同一バイトで戻る
        }

        [Fact]
        public void StaticMesh_Lod0KeepRatio_DefaultsToOne_AndRoundTrips()
        {
            AssetId wall = AssetId.New();
            AssetId roof = AssetId.New();
            StaticMeshAsset asset = MakeStatic(wall, roof);
            Assert.Equal(1.0f, asset.Lod0KeepRatio); // 既定 = 元のまま(旧アセットも項目が無ければこの値)
            asset.Lod0KeepRatio = 0.5f;
            string path = Path.Combine(_root, "keep.znasset");
            File.WriteAllBytes(path, _serializer.Write(asset, AssetId.New(), editorMetadata: null));
            var restored = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            Assert.Equal(0.5f, restored.Lod0KeepRatio);
        }

        [Fact]
        public void StaticMesh_ReductionQuality_DefaultsToStandard_AndRoundTrips()
        {
            StaticMeshAsset asset = MakeStatic(AssetId.New(), AssetId.New());
            Assert.Equal(StaticMeshReductionQuality.Standard, asset.ReductionQuality); // 既定 = 従来の cook(旧アセットも項目が無ければこの値)
            // wire 値は C++ の zen::MeshReductionQuality と同番号(cook へそのまま渡す。MeshReduction.md)。
            Assert.Equal(0, (int)StaticMeshReductionQuality.Standard);
            Assert.Equal(1, (int)StaticMeshReductionQuality.High);
            asset.ReductionQuality = StaticMeshReductionQuality.High;
            string path = Path.Combine(_root, "quality.znasset");
            File.WriteAllBytes(path, _serializer.Write(asset, AssetId.New(), editorMetadata: null));
            var restored = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            Assert.Equal(StaticMeshReductionQuality.High, restored.ReductionQuality);
        }

        [Fact]
        public void StaticMesh_Resave_PreservesGeometryBulk()
        {
            AssetId id = AssetId.New();
            string path = Path.Combine(_root, "resave.znasset");
            File.WriteAllBytes(path, _serializer.Write(MakeStatic(AssetId.New(), AssetId.New()), id, null));

            // resave 経路: Read(bulk は遅延)→ Write → bulk が透過で運ばれる。
            var loaded = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            File.WriteAllBytes(path, _serializer.Write(loaded, id, null));

            var again = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            Assert.Equal(FakeGeometry, again.Geometry!.Load());
        }

        [Fact]
        public void SkinnedMesh_SkeletonAppearsInImportMap()
        {
            AssetId skeleton = AssetId.New();
            var asset = new SkinnedMeshAsset
            {
                Name = "chr",
                Skeleton = new HardAssetId<SkeletonAsset>(skeleton),
                Geometry = new AssetBulkData(FakeGeometry),
            };
            string path = Path.Combine(_root, "chr.znasset");
            File.WriteAllBytes(path, _serializer.Write(asset, AssetId.New(), null));

            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Contains(header.Imports, import => import.Id == skeleton && import.Kind == AssetRefKind.Hard);
        }

        // ===== MergeSlots(純関数)=====

        private static List<StaticMaterialSlot> Slots(params (string Name, AssetId Id)[] slots) =>
            slots.Select(s => new StaticMaterialSlot
            {
                ImportedName = s.Name,
                Material = new HardAssetId<Material.MaterialAsset>(s.Id),
            }).ToList();

        [Fact]
        public void MergeSlots_PreservesAssignments_AppendsNew_KeepsMissing()
        {
            AssetId wall = AssetId.New();
            AssetId door = AssetId.New();
            List<StaticMaterialSlot> existing = Slots(("Wall", wall), ("Door", door));

            // 再 import: Door が消え、Roof が増え、Wall は残る。
            (List<StaticMaterialSlot> merged, List<uint> map) =
                MeshSourceComposer.MergeSlots(existing, new[] { "Wall", "Roof" });

            Assert.Equal(3, merged.Count);
            Assert.Equal(wall, merged[0].Material.Value);        // Wall: 割当保持
            Assert.Equal(door, merged[1].Material.Value);        // Door: FBX から消えても保持(UE 流)
            Assert.Equal("Roof", merged[2].ImportedName);        // Roof: 新規追加(未割当)
            Assert.False(merged[2].Material.Value.IsValid);
            Assert.Equal(new List<uint> { 0, 2 }, map);          // imported 0=Wall→永続0, 1=Roof→永続2
        }

        [Fact]
        public void MergeSlots_ReorderInFbx_MapsToStablePersistentIndices()
        {
            AssetId a = AssetId.New();
            AssetId b = AssetId.New();
            List<StaticMaterialSlot> existing = Slots(("A", a), ("B", b));

            // FBX 側で slot 順が B, A に入れ替わった。
            (List<StaticMaterialSlot> merged, List<uint> map) =
                MeshSourceComposer.MergeSlots(existing, new[] { "B", "A" });

            Assert.Equal(2, merged.Count);                        // 並べ替えでは増えない
            Assert.Equal(new List<uint> { 1, 0 }, map);           // imported 0=B→永続1, 1=A→永続0
            Assert.Equal(a, merged[0].Material.Value);            // 永続順は不変=割当がずれない
            Assert.Equal(b, merged[1].Material.Value);
        }

        [Fact]
        public void MergeSlots_FreshImport_IsIdentity()
        {
            (List<StaticMaterialSlot> merged, List<uint> map) =
                MeshSourceComposer.MergeSlots(new List<StaticMaterialSlot>(), new[] { "X", "Y", "Z" });
            Assert.Equal(3, merged.Count);
            Assert.Equal(new List<uint> { 0, 1, 2 }, map);
        }

        // FBX にマテリアルが無いノード(scene.json materials=[])でもサブメッシュは slot 0 を参照する。
        // スロット表が空のまま保存すると cook が code 6(slot map 範囲外)で失敗し、配置しても何も描かれない。
        [Fact]
        public void SlotPadding_CoversGeometrySlotsWhenSourceHasNoMaterials()
        {
            var builder = new MeshGeometryBuilder();
            builder.Vertices.Add(default);
            builder.Vertices.Add(default);
            builder.Vertices.Add(default);
            builder.Indices.AddRange(new uint[] { 0, 1, 2 });
            builder.SubMeshes.Add(new StaticMeshSubMesh { FirstIndex = 0, IndexCount = 3, MaterialSlot = 0 });
            builder.RecomputeBounds();
            byte[] geometry = builder.Encode();

            Assert.Equal(1, MeshSourceComposer.RequiredSlotCount(geometry));

            IReadOnlyList<(string ImportedName, AssetId Material)> padded =
                MeshSourceComposer.PadSlots(new List<(string, AssetId)>(), 1);
            Assert.Single(padded);
            Assert.Equal("Material_0", padded[0].ImportedName);
            Assert.False(padded[0].Material.IsValid);

            // 既に足りていれば不変。
            var given = new List<(string ImportedName, AssetId Material)> { ("Wall", AssetId.New()) };
            Assert.Same(given, MeshSourceComposer.PadSlots(given, 1));
            Assert.Equal(new[] { "A", "Material_1" }, MeshSourceComposer.PadNames(new[] { "A" }, 2));
        }
    }
}
