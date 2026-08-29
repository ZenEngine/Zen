using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ImportedMeshGeometry('ZMGI')の C# コーデック。C++ 正典 <c>MeshCook/ImportedMeshGeometry.h</c> の
    /// **バイト互換ミラー**(レイアウト・版・stride を同じ定数で持つ。変更は両言語同時=ゴールデンテストで固定)。
    /// 役割は AssetSystemV2_BulkApi.md の「型付き API」: bulk(<see cref="AssetBulkData"/>)は byte[] の箱のまま、
    /// 利用者は <see cref="MeshGeometryView"/>(ゼロコピー読み)と <see cref="MeshGeometryBuilder"/>(所有型・書き)を使う。
    /// <para>
    /// レイアウト(LE・全 POD):
    /// <c>[magic u32][version u16][kind u16][vertexStride u32][vertexCount u32][indexCount u32][subMeshCount u32]
    /// [boundsMin f32x3][boundsMax f32x3] subMeshes×n(12B) vertices×n(48B) indices×n(u32)</c>
    /// skinned は続けて <c>[jointCount u32][weightStride u32][quantMin f32x3][quantMax f32x3]
    /// weights×vertexCount(16B) jointPathHashes×jointCount(u64) inverseBind×12×jointCount(f32) jointBounds×jointCount(f32)</c>。
    /// </para>
    /// </summary>
    public static class ImportedMeshGeometry
    {
        public const uint Magic = 0x49474D5Au;      // 'ZMGI'(LE)
        public const ushort Version = 2;             // kImportedMeshGeometryVersion
        public const int HeaderSize = 4 + 2 + 2 + 4 * 4 + 6 * 4; // 48B
        public const int VertexStride = 48;          // sizeof(StaticMeshVertex)
        public const int SubMeshStride = 12;         // sizeof(StaticMeshSubMesh)
        public const int SkinWeightStride = 16;      // sizeof(SkinWeight)
        public const int SkinnedHeaderSize = 4 + 4 + 6 * 4; // 32B
    }

    /// <summary>ZMGI の kind(u16)。C++ <c>ImportedMeshKind</c> と同値。</summary>
    public enum MeshGeometryKind : ushort
    {
        Static = 1,
        Skinned = 2,
    }

    /// <summary>C++ <c>StaticMeshVertex</c>(48B)のミラー。</summary>
    [StructLayout(LayoutKind.Sequential, Pack = 4)]
    public struct StaticMeshVertex
    {
        public float PositionX, PositionY, PositionZ;
        public float NormalX, NormalY, NormalZ;
        public float U, V;
        public float TangentX, TangentY, TangentZ, TangentW; // w = handedness(0 = 持ち込みなし)
    }

    /// <summary>C++ <c>StaticMeshSubMesh</c>(12B)のミラー。</summary>
    [StructLayout(LayoutKind.Sequential, Pack = 4)]
    public struct StaticMeshSubMesh
    {
        public uint FirstIndex;
        public uint IndexCount;
        public uint MaterialSlot;
    }

    /// <summary>C++ <c>SkinWeight</c>(16B)のミラー。</summary>
    [StructLayout(LayoutKind.Sequential, Pack = 2)]
    public struct SkinWeight
    {
        public ushort Joint0, Joint1, Joint2, Joint3;
        public ushort Weight0, Weight1, Weight2, Weight3;
    }

    /// <summary>
    /// ZMGI blob の**ゼロコピー読み取りビュー**(呼び手所有: <see cref="AssetBulkData.Load"/> した byte[] の上に張る)。
    /// <see cref="TryParse"/> は C++ <c>ParseImportedMeshGeometry</c> と同じ検証(magic/version/kind/stride/サイズ整合・
    /// 余りバイト=失敗)で fail-loud。
    /// </summary>
    public readonly struct MeshGeometryView
    {
        private readonly ReadOnlyMemory<byte> _bytes;
        private readonly int _subMeshOffset;
        private readonly int _vertexOffset;
        private readonly int _indexOffset;
        private readonly int _skinnedOffset; // skinned の追加ヘッダ先頭(static なら -1)

        public MeshGeometryKind Kind { get; }
        public int VertexCount { get; }
        public int IndexCount { get; }
        public int SubMeshCount { get; }
        public int TriangleCount => IndexCount / 3;
        public (float X, float Y, float Z) BoundsMin { get; }
        public (float X, float Y, float Z) BoundsMax { get; }
        /// <summary>skinned のみ(static は 0)。</summary>
        public int JointCount { get; }

        private MeshGeometryView(ReadOnlyMemory<byte> bytes, MeshGeometryKind kind, int vertexCount, int indexCount,
            int subMeshCount, (float, float, float) boundsMin, (float, float, float) boundsMax,
            int subMeshOffset, int vertexOffset, int indexOffset, int skinnedOffset, int jointCount)
        {
            _bytes = bytes;
            Kind = kind;
            VertexCount = vertexCount;
            IndexCount = indexCount;
            SubMeshCount = subMeshCount;
            BoundsMin = boundsMin;
            BoundsMax = boundsMax;
            _subMeshOffset = subMeshOffset;
            _vertexOffset = vertexOffset;
            _indexOffset = indexOffset;
            _skinnedOffset = skinnedOffset;
            JointCount = jointCount;
        }

        public ReadOnlySpan<StaticMeshSubMesh> SubMeshes =>
            MemoryMarshal.Cast<byte, StaticMeshSubMesh>(_bytes.Span.Slice(_subMeshOffset, SubMeshCount * ImportedMeshGeometry.SubMeshStride));

        public ReadOnlySpan<StaticMeshVertex> Vertices =>
            MemoryMarshal.Cast<byte, StaticMeshVertex>(_bytes.Span.Slice(_vertexOffset, VertexCount * ImportedMeshGeometry.VertexStride));

        public ReadOnlySpan<uint> Indices =>
            MemoryMarshal.Cast<byte, uint>(_bytes.Span.Slice(_indexOffset, IndexCount * 4));

        /// <summary>skinned のみ(static は空)。頂点と同数。</summary>
        public ReadOnlySpan<SkinWeight> Weights => Kind != MeshGeometryKind.Skinned ? default
            : MemoryMarshal.Cast<byte, SkinWeight>(_bytes.Span.Slice(_skinnedOffset + ImportedMeshGeometry.SkinnedHeaderSize,
                VertexCount * ImportedMeshGeometry.SkinWeightStride));

        /// <summary>skinned のみ。ジョイントのパスハッシュ(u64)。</summary>
        public ReadOnlySpan<ulong> JointPathHashes => Kind != MeshGeometryKind.Skinned ? default
            : MemoryMarshal.Cast<byte, ulong>(_bytes.Span.Slice(
                _skinnedOffset + ImportedMeshGeometry.SkinnedHeaderSize + VertexCount * ImportedMeshGeometry.SkinWeightStride,
                JointCount * 8));

        /// <summary>
        /// 検証付きパース。失敗理由は <paramref name="error"/>(fail-loud。呼び手はユーザー向けメッセージに使える)。
        /// </summary>
        public static bool TryParse(ReadOnlyMemory<byte> bytes, out MeshGeometryView view, out string error)
        {
            view = default;
            ReadOnlySpan<byte> s = bytes.Span;
            if (s.Length < ImportedMeshGeometry.HeaderSize)
            {
                error = $"ZMGI: ヘッダが短い({s.Length}B < {ImportedMeshGeometry.HeaderSize}B)";
                return false;
            }
            if (BinaryPrimitives.ReadUInt32LittleEndian(s) != ImportedMeshGeometry.Magic)
            {
                error = "ZMGI: magic 不一致";
                return false;
            }
            ushort version = BinaryPrimitives.ReadUInt16LittleEndian(s[4..]);
            if (version != ImportedMeshGeometry.Version)
            {
                error = $"ZMGI: version {version}(期待 {ImportedMeshGeometry.Version}。元 FBX/glTF から再 import が必要)";
                return false;
            }
            ushort kindRaw = BinaryPrimitives.ReadUInt16LittleEndian(s[6..]);
            if (kindRaw is not (1 or 2))
            {
                error = $"ZMGI: kind {kindRaw} は未知";
                return false;
            }
            var kind = (MeshGeometryKind)kindRaw;
            uint stride = BinaryPrimitives.ReadUInt32LittleEndian(s[8..]);
            if (stride != ImportedMeshGeometry.VertexStride)
            {
                error = $"ZMGI: vertexStride {stride}(期待 {ImportedMeshGeometry.VertexStride})";
                return false;
            }
            uint vertexCount = BinaryPrimitives.ReadUInt32LittleEndian(s[12..]);
            uint indexCount = BinaryPrimitives.ReadUInt32LittleEndian(s[16..]);
            uint subMeshCount = BinaryPrimitives.ReadUInt32LittleEndian(s[20..]);
            var boundsMin = (ReadF32(s, 24), ReadF32(s, 28), ReadF32(s, 32));
            var boundsMax = (ReadF32(s, 36), ReadF32(s, 40), ReadF32(s, 44));

            long cursor = ImportedMeshGeometry.HeaderSize;
            int subMeshOffset = (int)cursor;
            cursor += (long)subMeshCount * ImportedMeshGeometry.SubMeshStride;
            long vertexOffset = cursor;
            cursor += (long)vertexCount * ImportedMeshGeometry.VertexStride;
            long indexOffset = cursor;
            cursor += (long)indexCount * 4;
            int skinnedOffset = -1;
            uint jointCount = 0;
            if (cursor > s.Length)
            {
                error = $"ZMGI: 配列がサイズを超える(必要 {cursor}B / 実 {s.Length}B)";
                return false;
            }
            if (kind == MeshGeometryKind.Skinned)
            {
                if (cursor + ImportedMeshGeometry.SkinnedHeaderSize > s.Length)
                {
                    error = "ZMGI(skinned): 追加ヘッダが短い";
                    return false;
                }
                skinnedOffset = (int)cursor;
                jointCount = BinaryPrimitives.ReadUInt32LittleEndian(s[(int)cursor..]);
                uint weightStride = BinaryPrimitives.ReadUInt32LittleEndian(s[((int)cursor + 4)..]);
                if (weightStride != ImportedMeshGeometry.SkinWeightStride)
                {
                    error = $"ZMGI(skinned): weightStride {weightStride}(期待 {ImportedMeshGeometry.SkinWeightStride})";
                    return false;
                }
                cursor += ImportedMeshGeometry.SkinnedHeaderSize;
                cursor += (long)vertexCount * ImportedMeshGeometry.SkinWeightStride; // weights
                cursor += (long)jointCount * 8;                                        // jointPathHashes
                cursor += (long)jointCount * 12 * 4;                                   // inverseBind
                cursor += (long)jointCount * 4;                                        // jointBounds
            }
            if (cursor != s.Length)
            {
                error = $"ZMGI: サイズ不整合(期待 {cursor}B / 実 {s.Length}B)";
                return false;
            }
            view = new MeshGeometryView(bytes, kind, (int)vertexCount, (int)indexCount, (int)subMeshCount,
                boundsMin, boundsMax, subMeshOffset, (int)vertexOffset, (int)indexOffset, skinnedOffset, (int)jointCount);
            error = string.Empty;
            return true;
        }

        private static float ReadF32(ReadOnlySpan<byte> s, int offset) =>
            BitConverter.Int32BitsToSingle(BinaryPrimitives.ReadInt32LittleEndian(s[offset..]));
    }

    /// <summary>
    /// ZMGI(static)の**所有型ビルダー**(書き側)。import 由来の操作(ピボット移動・サブメッシュ結合等)や
    /// テストのフィクスチャに使う。<see cref="Encode"/> は C++ <c>BuildImportedMeshGeometry</c> とバイト一致。
    /// skinned の書きは未対応(書き手が Fbx2Asset しか無い。必要になったら追加)。
    /// </summary>
    public sealed class MeshGeometryBuilder
    {
        public List<StaticMeshVertex> Vertices { get; } = new();
        public List<uint> Indices { get; } = new();
        public List<StaticMeshSubMesh> SubMeshes { get; } = new();
        public (float X, float Y, float Z) BoundsMin { get; set; }
        public (float X, float Y, float Z) BoundsMax { get; set; }

        /// <summary>既存ビューから所有コピーを作る(static のみ)。</summary>
        public static MeshGeometryBuilder From(in MeshGeometryView view)
        {
            if (view.Kind != MeshGeometryKind.Static)
            {
                throw new NotSupportedException("MeshGeometryBuilder は static kind のみ対応");
            }
            var b = new MeshGeometryBuilder { BoundsMin = view.BoundsMin, BoundsMax = view.BoundsMax };
            b.Vertices.AddRange(view.Vertices.ToArray());
            b.Indices.AddRange(view.Indices.ToArray());
            b.SubMeshes.AddRange(view.SubMeshes.ToArray());
            return b;
        }

        /// <summary>頂点位置から bounds を計算し直す(空なら 0)。</summary>
        public void RecomputeBounds()
        {
            if (Vertices.Count == 0)
            {
                BoundsMin = BoundsMax = (0, 0, 0);
                return;
            }
            float minX = float.MaxValue, minY = float.MaxValue, minZ = float.MaxValue;
            float maxX = float.MinValue, maxY = float.MinValue, maxZ = float.MinValue;
            foreach (StaticMeshVertex v in Vertices)
            {
                minX = Math.Min(minX, v.PositionX); minY = Math.Min(minY, v.PositionY); minZ = Math.Min(minZ, v.PositionZ);
                maxX = Math.Max(maxX, v.PositionX); maxY = Math.Max(maxY, v.PositionY); maxZ = Math.Max(maxZ, v.PositionZ);
            }
            BoundsMin = (minX, minY, minZ);
            BoundsMax = (maxX, maxY, maxZ);
        }

        public byte[] Encode()
        {
            int size = ImportedMeshGeometry.HeaderSize
                + SubMeshes.Count * ImportedMeshGeometry.SubMeshStride
                + Vertices.Count * ImportedMeshGeometry.VertexStride
                + Indices.Count * 4;
            var bytes = new byte[size];
            Span<byte> s = bytes;
            BinaryPrimitives.WriteUInt32LittleEndian(s, ImportedMeshGeometry.Magic);
            BinaryPrimitives.WriteUInt16LittleEndian(s[4..], ImportedMeshGeometry.Version);
            BinaryPrimitives.WriteUInt16LittleEndian(s[6..], (ushort)MeshGeometryKind.Static);
            BinaryPrimitives.WriteUInt32LittleEndian(s[8..], ImportedMeshGeometry.VertexStride);
            BinaryPrimitives.WriteUInt32LittleEndian(s[12..], (uint)Vertices.Count);
            BinaryPrimitives.WriteUInt32LittleEndian(s[16..], (uint)Indices.Count);
            BinaryPrimitives.WriteUInt32LittleEndian(s[20..], (uint)SubMeshes.Count);
            WriteF32(s, 24, BoundsMin.X); WriteF32(s, 28, BoundsMin.Y); WriteF32(s, 32, BoundsMin.Z);
            WriteF32(s, 36, BoundsMax.X); WriteF32(s, 40, BoundsMax.Y); WriteF32(s, 44, BoundsMax.Z);
            int cursor = ImportedMeshGeometry.HeaderSize;
            MemoryMarshal.AsBytes(CollectionsMarshal.AsSpan(SubMeshes)).CopyTo(s[cursor..]);
            cursor += SubMeshes.Count * ImportedMeshGeometry.SubMeshStride;
            MemoryMarshal.AsBytes(CollectionsMarshal.AsSpan(Vertices)).CopyTo(s[cursor..]);
            cursor += Vertices.Count * ImportedMeshGeometry.VertexStride;
            MemoryMarshal.AsBytes(CollectionsMarshal.AsSpan(Indices)).CopyTo(s[cursor..]);
            return bytes;
        }

        private static void WriteF32(Span<byte> s, int offset, float value) =>
            BinaryPrimitives.WriteInt32LittleEndian(s[offset..], BitConverter.SingleToInt32Bits(value));
    }

    /// <summary>LOD 1 段ぶんの要約(bulk を開かずに読める統計)。</summary>
    public sealed class MeshLodSummary
    {
        [ZnProperty] public int Vertices { get; set; }
        [ZnProperty] public int Triangles { get; set; }
        [ZnProperty] public int SubMeshes { get; set; }
    }

    /// <summary>
    /// メッシュソースの要約(AssetSystemV2_BulkApi.md §5「要約は bulk の外」)。import 時に機械生成して
    /// payload(ZTFS)へ保存し、プレビュー統計・詳細パネル・Python はこれを読む(bulk 内ヘッダの覗き見は廃止)。
    /// <see cref="Lods"/>[0] = LOD0(= bulk 行 0)。static は 1 要素。
    /// </summary>
    public sealed class MeshSummary
    {
        [ZnProperty] public List<MeshLodSummary> Lods { get; set; } = new();
        [ZnProperty] public float BoundsMinX { get; set; }
        [ZnProperty] public float BoundsMinY { get; set; }
        [ZnProperty] public float BoundsMinZ { get; set; }
        [ZnProperty] public float BoundsMaxX { get; set; }
        [ZnProperty] public float BoundsMaxY { get; set; }
        [ZnProperty] public float BoundsMaxZ { get; set; }

        public bool IsEmpty => Lods.Count == 0;

        public static MeshLodSummary LodOf(in MeshGeometryView view) => new()
        {
            Vertices = view.VertexCount,
            Triangles = view.TriangleCount,
            SubMeshes = view.SubMeshCount,
        };

        public void SetBounds(in MeshGeometryView view)
        {
            (BoundsMinX, BoundsMinY, BoundsMinZ) = view.BoundsMin;
            (BoundsMaxX, BoundsMaxY, BoundsMaxZ) = view.BoundsMax;
        }
    }
}
