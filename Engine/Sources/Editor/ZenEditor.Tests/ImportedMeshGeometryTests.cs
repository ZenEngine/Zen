using System;
using System.IO;
using System.Text.RegularExpressions;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ZMGI コーデック(C# ミラー)の契約: 往復一致 / C++ 正典ヘッダとの定数ロック / fail-loud 検証 /
    /// MeshSourceData(要約・ハッシュ・Replace)/ 要約の永続化。AssetSystemV2_BulkApi.md の先行実装(StaticMesh)。
    /// </summary>
    public sealed class ImportedMeshGeometryTests : IDisposable
    {
        private readonly AssetSerializer _serializer;
        private readonly string _root;

        public ImportedMeshGeometryTests()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(StaticMeshAsset), DisplayName = "StaticMesh" });
            _serializer = new AssetSerializer(types);
            _root = Path.Combine(Path.GetTempPath(), "zen-zmgi-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        private static MeshGeometryBuilder Quad()
        {
            var b = new MeshGeometryBuilder();
            b.Vertices.Add(new StaticMeshVertex { PositionX = -1, PositionY = 0, PositionZ = -1, NormalY = 1, U = 0, V = 0, TangentX = 1, TangentW = 1 });
            b.Vertices.Add(new StaticMeshVertex { PositionX = 1, PositionY = 0, PositionZ = -1, NormalY = 1, U = 1, V = 0, TangentX = 1, TangentW = 1 });
            b.Vertices.Add(new StaticMeshVertex { PositionX = 1, PositionY = 2, PositionZ = 1, NormalY = 1, U = 1, V = 1, TangentX = 1, TangentW = 1 });
            b.Vertices.Add(new StaticMeshVertex { PositionX = -1, PositionY = 0, PositionZ = 1, NormalY = 1, U = 0, V = 1, TangentX = 1, TangentW = 1 });
            b.Indices.AddRange(new uint[] { 0, 1, 2, 0, 2, 3 });
            b.SubMeshes.Add(new StaticMeshSubMesh { FirstIndex = 0, IndexCount = 6, MaterialSlot = 0 });
            b.RecomputeBounds();
            return b;
        }

        [Fact]
        public void EncodeThenParse_RoundTripsEveryField()
        {
            MeshGeometryBuilder b = Quad();
            byte[] bytes = b.Encode();
            Assert.Equal(ImportedMeshGeometry.HeaderSize + 12 + 4 * 48 + 6 * 4 + 8, bytes.Length); // v3: 末尾の追加属性ヘッダ 8B

            Assert.True(MeshGeometryView.TryParse(bytes, out MeshGeometryView v, out string error), error);
            Assert.Equal(MeshGeometryKind.Static, v.Kind);
            Assert.Equal(4, v.VertexCount);
            Assert.Equal(6, v.IndexCount);
            Assert.Equal(2, v.TriangleCount);
            Assert.Equal(1, v.SubMeshCount);
            Assert.Equal((-1f, 0f, -1f), v.BoundsMin);
            Assert.Equal((1f, 2f, 1f), v.BoundsMax);
            Assert.Equal(1f, v.Vertices[2].U);
            Assert.Equal(2f, v.Vertices[2].PositionY);
            Assert.Equal(3u, v.Indices[5]);
            Assert.Equal(6u, v.SubMeshes[0].IndexCount);
            Assert.Equal(0, v.JointCount);
            Assert.True(v.Weights.IsEmpty);
            Assert.Equal(0u, v.VertexAttributeFlags);
            Assert.True(v.VertexAttributes.IsEmpty);

            // ビュー → ビルダー → 再エンコードでバイト一致(決定性)。
            Assert.Equal(bytes, MeshGeometryBuilder.From(v).Encode());
        }

        private static MeshGeometryBuilder QuadWithAttributes()
        {
            MeshGeometryBuilder b = Quad();
            for (int i = 0; i < b.Vertices.Count; ++i)
            {
                b.VertexAttributes.Add(new StaticMeshVertexAttributes
                {
                    U1 = 0.25f * i, V1 = 1.0f - 0.25f * i, R = (byte)(60 * i), G = 200, B = 10, A = 255,
                });
            }
            b.VertexAttributeFlags = ImportedMeshGeometry.VertexAttributeColor0 | ImportedMeshGeometry.VertexAttributeUv1;
            return b;
        }

        [Fact]
        public void VertexAttributes_RoundTripAndRebuildByteIdentical()
        {
            // v3 の追加属性(頂点カラー / UV1。VertexColorUv1.md §2.4)。往復で値と flags が残り、ビルダー経由で同じバイト列になる。
            byte[] bytes = QuadWithAttributes().Encode();
            Assert.Equal(ImportedMeshGeometry.HeaderSize + 12 + 4 * 48 + 6 * 4 + 8 + 4 * 12, bytes.Length);
            Assert.True(MeshGeometryView.TryParse(bytes, out MeshGeometryView v, out string error), error);
            Assert.Equal(3u, v.VertexAttributeFlags);
            Assert.Equal(4, v.VertexAttributes.Length);
            Assert.Equal(0.5f, v.VertexAttributes[2].U1);
            Assert.Equal((byte)120, v.VertexAttributes[2].R);
            Assert.Equal(bytes, MeshGeometryBuilder.From(v).Encode());
        }

        [Fact]
        public void Version2_WithoutAttributeBlock_ParsesAsNoAttributes()
        {
            // 既存アセット(v2 = 末尾ブロック無し)は再 import せずに読める(追加属性なし)。
            byte[] v3 = Quad().Encode();
            byte[] v2 = v3[..^ImportedMeshGeometry.VertexAttributeHeaderSize];
            BitConverter.GetBytes((ushort)2).CopyTo(v2, 4);
            Assert.True(MeshGeometryView.TryParse(v2, out MeshGeometryView v, out string error), error);
            Assert.Equal(0u, v.VertexAttributeFlags);
            Assert.True(v.VertexAttributes.IsEmpty);
            Assert.Equal(4, v.VertexCount);
        }

        [Theory]
        [InlineData("unknownFlag")]
        [InlineData("attributeStride")]
        [InlineData("attributesTruncated")]
        public void VertexAttributes_FailLoudOnCorruption(string mode)
        {
            byte[] bytes = QuadWithAttributes().Encode();
            int blockStart = ImportedMeshGeometry.HeaderSize + 12 + 4 * 48 + 6 * 4;
            switch (mode)
            {
                case "unknownFlag": bytes[blockStart] |= 0x80; break;
                case "attributeStride": bytes[blockStart + 4] = 8; break;
                case "attributesTruncated": bytes = bytes[..^4]; break;
            }
            Assert.False(MeshGeometryView.TryParse(bytes, out _, out string error));
            Assert.False(string.IsNullOrEmpty(error));
        }

        [Fact]
        public void VertexAttributes_MismatchedCountIsRejectedOnEncode()
        {
            MeshGeometryBuilder b = QuadWithAttributes();
            b.VertexAttributes.RemoveAt(0);
            Assert.Throws<InvalidOperationException>(() => b.Encode());
        }

        [Fact]
        public void HeaderLayout_MatchesDocumentedOffsets()
        {
            byte[] bytes = Quad().Encode();
            Assert.Equal(0x49474D5Au, BitConverter.ToUInt32(bytes, 0));   // 'ZMGI'
            Assert.Equal((ushort)3, BitConverter.ToUInt16(bytes, 4));      // version
            Assert.Equal((ushort)1, BitConverter.ToUInt16(bytes, 6));      // kind = static
            Assert.Equal(48u, BitConverter.ToUInt32(bytes, 8));            // vertexStride
            Assert.Equal(4u, BitConverter.ToUInt32(bytes, 12));            // vertexCount
            Assert.Equal(6u, BitConverter.ToUInt32(bytes, 16));            // indexCount
            Assert.Equal(1u, BitConverter.ToUInt32(bytes, 20));            // subMeshCount
            Assert.Equal(-1f, BitConverter.ToSingle(bytes, 24));           // boundsMin.x
            Assert.Equal(2f, BitConverter.ToSingle(bytes, 40));            // boundsMax.y
        }

        [Fact]
        public void Constants_LockToCppCanonicalHeader()
        {
            // C++ 正典(MeshCook/ImportedMeshGeometry.h / RenderMesh.h / SkinnedMesh.h)から定数を読み、C# ミラーと突き合わせる。
            // レイアウト変更は両言語同時でなければここで落ちる。ソースツリー外で走る場合はスキップ。
            string? engine = FindEngineSources();
            if (engine == null)
            {
                return;
            }
            string geo = File.ReadAllText(Path.Combine(engine, "MeshCook", "Public", "ZnMeshCook", "ImportedMeshGeometry.h"));
            Match version = Regex.Match(geo, @"kImportedMeshGeometryVersion\{\s*(\d+)\s*\}");
            Assert.True(version.Success, "kImportedMeshGeometryVersion が見つからない");
            Assert.Equal(ImportedMeshGeometry.Version, ushort.Parse(version.Groups[1].Value));
            Match magic = Regex.Match(geo, @"kImportedMeshGeometryMagic\{\s*0x([0-9A-Fa-f]+)u?\s*\}");
            Assert.True(magic.Success);
            Assert.Equal(ImportedMeshGeometry.Magic, Convert.ToUInt32(magic.Groups[1].Value, 16));
            Match minVersion = Regex.Match(geo, @"kImportedMeshGeometryMinVersion\{\s*(\d+)\s*\}");
            Assert.True(minVersion.Success, "kImportedMeshGeometryMinVersion が見つからない");
            Assert.Equal(ImportedMeshGeometry.MinVersion, ushort.Parse(minVersion.Groups[1].Value));

            string render = File.ReadAllText(Path.Combine(engine, "MeshCook", "Public", "ZnMeshCook", "RenderMesh.h"));
            Assert.Matches(@"static_assert\(sizeof\(StaticMeshVertex\)\s*==\s*48\)", render);
            Assert.Matches(@"static_assert\(sizeof\(StaticMeshVertexAttributes\)\s*==\s*12\)", render);
            Assert.Matches(@"kMeshVertexAttributeColor0\{\s*1u\s*<<\s*0\s*\}", render);
            Assert.Matches(@"kMeshVertexAttributeUv1\{\s*1u\s*<<\s*1\s*\}", render);
            string skinned = File.ReadAllText(Path.Combine(engine, "MeshCook", "Public", "ZnMeshCook", "SkinnedMesh.h"));
            Assert.Matches(@"static_assert\(sizeof\(SkinWeight\)\s*==\s*16\)", skinned);
        }

        private static string? FindEngineSources()
        {
            var dir = new DirectoryInfo(AppContext.BaseDirectory);
            while (dir != null)
            {
                string candidate = Path.Combine(dir.FullName, "Engine", "Sources", "MeshCook");
                if (Directory.Exists(candidate))
                {
                    return Path.Combine(dir.FullName, "Engine", "Sources");
                }
                dir = dir.Parent;
            }
            return null;
        }

        [Theory]
        [InlineData("truncated")]
        [InlineData("magic")]
        [InlineData("version")]
        [InlineData("stride")]
        [InlineData("trailing")]
        public void Parse_FailsLoudOnCorruption(string mode)
        {
            byte[] bytes = Quad().Encode();
            switch (mode)
            {
                case "truncated": bytes = bytes[..^7]; break;
                case "magic": bytes[0] ^= 0xFF; break;
                case "version": bytes[4] = 1; break;
                case "stride": bytes[8] = 32; break;
                case "trailing": Array.Resize(ref bytes, bytes.Length + 1); break;
            }
            Assert.False(MeshGeometryView.TryParse(bytes, out _, out string error));
            Assert.False(string.IsNullOrEmpty(error));
        }

        [Fact]
        public void MeshSourceData_RefreshReplaceAndSummaryPersist()
        {
            var asset = new StaticMeshAsset { Name = "quad", Geometry = new AssetBulkData(Quad().Encode()) };
            Assert.True(asset.Summary.IsEmpty);
            Assert.Equal(string.Empty, asset.GeometryHash);

            MeshSourceData.Refresh(asset);
            Assert.Single(asset.Summary.Lods);
            Assert.Equal(4, asset.Summary.Lods[0].Vertices);
            Assert.Equal(2, asset.Summary.Lods[0].Triangles);
            Assert.Equal(2f, asset.Summary.BoundsMaxY);
            Assert.Equal(64, asset.GeometryHash.Length);
            string hashBefore = asset.GeometryHash;

            // Load = 呼び手所有: bulk のキャッシュは残らない。
            MeshGeometryView view = asset.Source.Load(out byte[] owned);
            Assert.True(asset.Geometry!.IsLoaded); // メモリ内 bulk(ctor(byte[]))は常にロード済み=Unload 対象外
            Assert.Equal(4, view.VertexCount);

            // Replace = bulk・要約・ハッシュを同時更新。
            MeshGeometryBuilder edited = MeshGeometryBuilder.From(view);
            edited.Vertices.Add(new StaticMeshVertex { PositionX = 5, PositionY = 9, PositionZ = 0 });
            edited.Indices.AddRange(new uint[] { 0, 2, 4 });
            edited.SubMeshes[0] = new StaticMeshSubMesh { FirstIndex = 0, IndexCount = 9, MaterialSlot = 0 };
            edited.RecomputeBounds();
            asset.Source.Replace(edited);
            Assert.Equal(5, asset.Summary.Lods[0].Vertices);
            Assert.Equal(3, asset.Summary.Lods[0].Triangles);
            Assert.Equal(9f, asset.Summary.BoundsMaxY);
            Assert.NotEqual(hashBefore, asset.GeometryHash);

            // 要約とハッシュは payload に永続化され、bulk は行 0 のまま(C++ の行契約不変)。
            AssetId id = AssetId.New();
            string path = Path.Combine(_root, "quad.znasset");
            File.WriteAllBytes(path, _serializer.Write(asset, id, editorMetadata: null));
            var restored = Assert.IsType<StaticMeshAsset>(_serializer.Read(path));
            Assert.Equal(5, restored.Summary.Lods[0].Vertices);
            Assert.Equal(asset.GeometryHash, restored.GeometryHash);
            Assert.NotNull(restored.Geometry);
            Assert.False(restored.Geometry!.IsLoaded);
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Single(header.BulkChunks);
            Assert.Equal((ulong)edited.Encode().Length, header.BulkChunks[0].RawSize);

            // 旧アセット(要約なし)は EnsureSummary が bulk から一度だけ埋める。
            restored.Summary = new MeshSummary();
            Assert.True(restored.Source.EnsureSummary());
            Assert.Equal(5, restored.Summary.Lods[0].Vertices);
            Assert.False(restored.Geometry.IsLoaded); // 計算後もキャッシュは残さない
        }
    }
}
