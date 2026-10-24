#include <ZnMesh/MeshDescriptorCodec.h>

#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnMesh/MeshAttributeSet.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshTypes.h>

#include <ZnCore/AssertionMacros.h>
#include <cstring>
#include <type_traits>

namespace zen
{
    namespace
    {
        static_assert(std::is_trivially_copyable_v<MeshPointSkinWeights> && sizeof(MeshPointSkinWeights) == 52,
            "MeshPointSkinWeights layout changed; bump kMeshDescriptorBlobVersion.");
        static_assert(sizeof(Vector3f) == 12 && sizeof(MeshTexCoord2f) == 8 && sizeof(LinearColor) == 16,
            "Attribute value layout changed; bump kMeshDescriptorBlobVersion.");

        class BlobWriter final
        {
        public:
            void U8(uint8_t v) { _out.push_back(static_cast<std::byte>(v)); }
            void U16(uint16_t v) { Raw(&v, sizeof(v)); }
            void U32(uint32_t v) { Raw(&v, sizeof(v)); }
            void U64(uint64_t v) { Raw(&v, sizeof(v)); }
            void F32(float v) { Raw(&v, sizeof(v)); }
            void Raw(const void* data, size_t size)
            {
                if (size == 0)
                    return;
                const size_t offset = _out.size();
                _out.resize(offset + size);
                std::memcpy(_out.data() + offset, data, size);
            }
            void Str(const String& s)
            {
                U32(static_cast<uint32_t>(s.Len()));
                Raw(s.GetData(), s.Len() * sizeof(char8_t));
            }
            template<typename T>
            void Channel(const MeshAttributeChannel<T>& channel)
            {
                const zen::Span<const uint8_t> written = channel.WrittenMask();
                if (written.empty())
                {
                    U8(0);
                    return;
                }
                U8(1);
                Raw(written.data(), written.size());
                Raw(channel.Values().data(), channel.Values().size() * sizeof(T));
            }
            [[nodiscard]] std::vector<std::byte> Take() { return std::move(_out); }

        private:
            std::vector<std::byte> _out{};
        };

        class BlobReader final
        {
        public:
            explicit BlobReader(zen::Span<const std::byte> blob) noexcept : _blob{ blob } {}

            [[nodiscard]] bool U8(uint8_t& v) { return Raw(&v, sizeof(v)); }
            [[nodiscard]] bool U16(uint16_t& v) { return Raw(&v, sizeof(v)); }
            [[nodiscard]] bool U32(uint32_t& v) { return Raw(&v, sizeof(v)); }
            [[nodiscard]] bool U64(uint64_t& v) { return Raw(&v, sizeof(v)); }
            [[nodiscard]] bool F32(float& v) { return Raw(&v, sizeof(v)); }
            [[nodiscard]] bool Raw(void* data, size_t size)
            {
                if (size > _blob.size() - _cursor)
                    return false;
                if (size > 0)
                    std::memcpy(data, _blob.data() + _cursor, size);
                _cursor += size;
                return true;
            }
            /** サイズぶん進めて、その範囲の view を返す。 */
            [[nodiscard]] bool View(size_t size, zen::Span<const std::byte>& out)
            {
                if (size > _blob.size() - _cursor)
                    return false;
                out = zen::Span<const std::byte>{ _blob.data() + _cursor, size };
                _cursor += size;
                return true;
            }
            [[nodiscard]] bool Str(String& out)
            {
                uint32_t len{};
                if (!U32(len))
                    return false;
                zen::Span<const std::byte> bytes{};
                if (!View(static_cast<size_t>(len) * sizeof(char8_t), bytes))
                    return false;
                out = StringView{ reinterpret_cast<const char8_t*>(bytes.data()), static_cast<size_t>(len) };
                return true;
            }
            template<typename T>
            [[nodiscard]] bool Channel(MeshAttributeChannel<T>& channel, size_t elementCount)
            {
                uint8_t hasStorage{};
                if (!U8(hasStorage))
                    return false;
                if (hasStorage == 0)
                {
                    channel.Assign(elementCount, zen::Span<const T>{}, zen::Span<const uint8_t>{});
                    return true;
                }
                zen::Span<const std::byte> written{};
                zen::Span<const std::byte> values{};
                if (!View(elementCount, written) || !View(elementCount * sizeof(T), values))
                    return false;
                // T は POD なので生バイト → 一時配列へコピーして Assign(アラインメント非依存)。
                std::vector<T> typed(elementCount);
                if (elementCount > 0)
                    std::memcpy(typed.data(), values.data(), values.size());
                channel.Assign(elementCount,
                    zen::Span<const T>{ typed.data(), typed.size() },
                    zen::Span<const uint8_t>{ reinterpret_cast<const uint8_t*>(written.data()), written.size() });
                return true;
            }
            [[nodiscard]] bool AtEnd() const noexcept { return _cursor == _blob.size(); }

        private:
            zen::Span<const std::byte> _blob{};
            size_t _cursor{ 0 };
        };

        // 巨大カウントの偽 blob で resize が例外/OOM になる前に弾く上限(要素 ID は u32 未満)。
        [[nodiscard]] bool CountFits(uint32_t count, size_t remainingBytes, size_t minBytesPerElement) noexcept
        {
            return count < kInvalidMeshElementIndex
                && (minBytesPerElement == 0 || static_cast<size_t>(count) <= remainingBytes / minBytesPerElement);
        }
    }

    /** MeshDescriptor の private へ触る唯一の入口(friend)。 */
    class MeshDescriptorCodec final
    {
    public:
        static std::vector<std::byte> Build(const MeshDescriptor& mesh)
        {
            BlobWriter w{};
            w.U32(kMeshDescriptorBlobMagic);
            w.U16(kMeshDescriptorBlobVersion);
            w.U16(0);

            const uint32_t pointCount = static_cast<uint32_t>(mesh._pointPositions.size());
            const uint32_t faceVertexCount = static_cast<uint32_t>(mesh._faceVertexPoints.size());
            const uint32_t polygonCount = static_cast<uint32_t>(mesh._polygons.size());
            const uint32_t groupCount = static_cast<uint32_t>(mesh._polygonGroups.size());
            w.U32(pointCount);
            w.U32(faceVertexCount);
            w.U32(polygonCount);
            w.U32(groupCount);
            w.U32(static_cast<uint32_t>(mesh._skinJoints.size()));
            w.U32(static_cast<uint32_t>(mesh._morphTargets.size()));
            for (const MeshAttributeSet& set : mesh._customAttributes)
                w.U32(static_cast<uint32_t>(set.ChannelCount()));
            w.U32(kMaxMeshTexCoordChannels);
            w.U32(kMaxMeshColorChannels);
            w.U32(kMaxMeshSkinInfluences);

            w.Raw(mesh._pointPositions.data(), mesh._pointPositions.size() * sizeof(Vector3f));
            static_assert(sizeof(MeshPointId) == sizeof(uint32_t));
            w.Raw(mesh._faceVertexPoints.data(), mesh._faceVertexPoints.size() * sizeof(MeshPointId));

            for (const MeshPolygon& polygon : mesh._polygons)
            {
                w.U32(polygon.firstFaceVertex.GetValue());
                w.U32(polygon.faceVertexCount);
                w.U32(polygon.polygonGroup.GetValue());
                w.U32(polygon.smoothingGroup);
                w.U8(static_cast<uint8_t>(polygon.smoothingMode));
                w.U8(0); w.U8(0); w.U8(0);
            }
            for (const MeshPolygonGroup& group : mesh._polygonGroups)
            {
                w.Str(group.name);
                w.U32(group.importedMaterialIndex);
            }

            w.Channel(mesh._pointAttributes.sourceIndices);
            w.Channel(mesh._pointAttributes.skinWeights);

            w.Channel(mesh._faceVertexAttributes.normals);
            w.Channel(mesh._faceVertexAttributes.tangents);
            w.Channel(mesh._faceVertexAttributes.bitangents);
            for (const MeshAttributeChannel<MeshTexCoord2f>& channel : mesh._faceVertexAttributes.texCoords)
                w.Channel(channel);
            for (const MeshAttributeChannel<LinearColor>& channel : mesh._faceVertexAttributes.colors)
                w.Channel(channel);

            for (const MeshSkinJoint& joint : mesh._skinJoints)
            {
                w.U64(joint.pathHash);
                w.Raw(joint.inverseBind.data(), joint.inverseBind.size() * sizeof(float));
            }

            for (const MeshMorphTarget& target : mesh._morphTargets)
            {
                w.Str(target.name);
                w.Channel(target.pointDeltas);
                w.Channel(target.faceVertexNormalDeltas);
            }

            for (const MeshAttributeSet& set : mesh._customAttributes)
            {
                for (const MeshAttributeSet::Channel& channel : set.Channels())
                {
                    w.Str(channel.name);
                    w.U8(static_cast<uint8_t>(channel.type));
                    w.U8(0); w.U8(0); w.U8(0);
                    if (!channel.HasStorage())
                    {
                        w.U8(0);
                        continue;
                    }
                    w.U8(1);
                    w.Raw(channel.written.data(), channel.written.size());
                    w.Raw(channel.values.data(), channel.values.size());
                }
            }
            return w.Take();
        }

        static bool Parse(zen::Span<const std::byte> blob, MeshDescriptor& out)
        {
            out.Clear();
            const bool ok = ParseInto(blob, out);
            if (!ok)
                out.Clear();
            return ok;
        }

    private:
        static bool ParseInto(zen::Span<const std::byte> blob, MeshDescriptor& out)
        {
            BlobReader r{ blob };
            uint32_t magic{};
            uint16_t version{}, reserved{};
            if (!r.U32(magic) || magic != kMeshDescriptorBlobMagic)
                return false;
            if (!r.U16(version) || version != kMeshDescriptorBlobVersion || !r.U16(reserved))
                return false;

            uint32_t pointCount{}, faceVertexCount{}, polygonCount{}, groupCount{}, skinJointCount{}, morphCount{};
            uint32_t customCounts[static_cast<size_t>(MeshElementKind::Count)]{};
            uint32_t texCoordChannels{}, colorChannels{}, skinInfluences{};
            if (!r.U32(pointCount) || !r.U32(faceVertexCount) || !r.U32(polygonCount) || !r.U32(groupCount)
                || !r.U32(skinJointCount) || !r.U32(morphCount))
                return false;
            for (uint32_t& c : customCounts)
            {
                if (!r.U32(c))
                    return false;
            }
            if (!r.U32(texCoordChannels) || !r.U32(colorChannels) || !r.U32(skinInfluences))
                return false;
            if (texCoordChannels != kMaxMeshTexCoordChannels || colorChannels != kMaxMeshColorChannels || skinInfluences != kMaxMeshSkinInfluences)
                return false;

            const size_t remaining = blob.size();
            if (!CountFits(pointCount, remaining, sizeof(Vector3f)) || !CountFits(faceVertexCount, remaining, sizeof(uint32_t))
                || !CountFits(polygonCount, remaining, 20) || !CountFits(groupCount, remaining, 8)
                || !CountFits(skinJointCount, remaining, 8 + 12 * sizeof(float)) || !CountFits(morphCount, remaining, 6))
                return false;
            for (const uint32_t c : customCounts)
            {
                if (!CountFits(c, remaining, 9))
                    return false;
            }

            // --- 要素本体 ---
            out._pointPositions.resize(pointCount);
            if (!r.Raw(out._pointPositions.data(), static_cast<size_t>(pointCount) * sizeof(Vector3f)))
                return false;
            out._faceVertexPoints.resize(faceVertexCount);
            if (!r.Raw(out._faceVertexPoints.data(), static_cast<size_t>(faceVertexCount) * sizeof(MeshPointId)))
                return false;
            for (const MeshPointId point : out._faceVertexPoints)
            {
                if (point.GetValue() >= pointCount)
                    return false;
            }

            out._polygons.resize(polygonCount);
            for (MeshPolygon& polygon : out._polygons)
            {
                uint32_t first{}, count{}, group{}, smoothing{};
                uint8_t mode{}, pad0{}, pad1{}, pad2{};
                if (!r.U32(first) || !r.U32(count) || !r.U32(group) || !r.U32(smoothing)
                    || !r.U8(mode) || !r.U8(pad0) || !r.U8(pad1) || !r.U8(pad2))
                    return false;
                if (count < 3 || first >= faceVertexCount || static_cast<uint64_t>(first) + count > faceVertexCount)
                    return false;
                if (group != kInvalidMeshElementIndex && group >= groupCount)
                    return false;
                if (mode > static_cast<uint8_t>(MeshSmoothingMode::GroupMask))
                    return false;
                polygon.firstFaceVertex = MeshFaceVertexId{ first };
                polygon.faceVertexCount = count;
                polygon.polygonGroup = MeshPolygonGroupId{ group };
                polygon.smoothingGroup = smoothing;
                polygon.smoothingMode = static_cast<MeshSmoothingMode>(mode);
            }
            out._polygonGroups.resize(groupCount);
            for (MeshPolygonGroup& group : out._polygonGroups)
            {
                if (!r.Str(group.name) || !r.U32(group.importedMaterialIndex))
                    return false;
            }

            // --- 固定チャンネル ---
            if (!r.Channel(out._pointAttributes.sourceIndices, pointCount)
                || !r.Channel(out._pointAttributes.skinWeights, pointCount))
                return false;
            if (!r.Channel(out._faceVertexAttributes.normals, faceVertexCount)
                || !r.Channel(out._faceVertexAttributes.tangents, faceVertexCount)
                || !r.Channel(out._faceVertexAttributes.bitangents, faceVertexCount))
                return false;
            for (MeshAttributeChannel<MeshTexCoord2f>& channel : out._faceVertexAttributes.texCoords)
            {
                if (!r.Channel(channel, faceVertexCount))
                    return false;
            }
            for (MeshAttributeChannel<LinearColor>& channel : out._faceVertexAttributes.colors)
            {
                if (!r.Channel(channel, faceVertexCount))
                    return false;
            }

            // --- スキン ---
            out._skinJoints.resize(skinJointCount);
            for (MeshSkinJoint& joint : out._skinJoints)
            {
                if (!r.U64(joint.pathHash) || !r.Raw(joint.inverseBind.data(), joint.inverseBind.size() * sizeof(float)))
                    return false;
            }

            // --- モーフ ---
            out._morphTargets.resize(morphCount);
            for (MeshMorphTarget& target : out._morphTargets)
            {
                if (!r.Str(target.name) || !r.Channel(target.pointDeltas, pointCount)
                    || !r.Channel(target.faceVertexNormalDeltas, faceVertexCount))
                    return false;
            }

            // --- 任意属性 ---
            for (size_t kindIndex = 0; kindIndex < static_cast<size_t>(MeshElementKind::Count); ++kindIndex)
            {
                MeshAttributeSet& set = out._customAttributes[kindIndex];
                const size_t elementCount = out.GetElementCount(static_cast<MeshElementKind>(kindIndex));
                set.Resize(elementCount);
                for (uint32_t i = 0; i < customCounts[kindIndex]; ++i)
                {
                    String name{};
                    uint8_t type{}, pad0{}, pad1{}, pad2{}, hasStorage{};
                    if (!r.Str(name) || !r.U8(type) || !r.U8(pad0) || !r.U8(pad1) || !r.U8(pad2) || !r.U8(hasStorage))
                        return false;
                    if (type >= static_cast<uint8_t>(MeshAttributeType::Count))
                        return false;
                    const uint32_t channel = set.Add(name.ToView(), static_cast<MeshAttributeType>(type));
                    if (channel == kInvalidMeshElementIndex || channel != i)
                        return false; // 同名重複 = 不正 blob
                    if (hasStorage == 0)
                        continue;
                    const uint32_t stride = MeshAttributeTypeSize(static_cast<MeshAttributeType>(type));
                    zen::Span<const std::byte> written{};
                    zen::Span<const std::byte> values{};
                    if (!r.View(elementCount, written) || !r.View(elementCount * stride, values))
                        return false;
                    set.AssignRaw(channel, values,
                        zen::Span<const uint8_t>{ reinterpret_cast<const uint8_t*>(written.data()), written.size() });
                }
            }

            if (!r.AtEnd())
                return false;

            // 派生データは持たない = 初回参照で再構築させる。
            out._pointConnectivity.resize(pointCount);
            out._edgesDirty = true;
            out._pointConnectivityDirty = true;
            return true;
        }
    };

    std::vector<std::byte> BuildMeshDescriptorBlob(const MeshDescriptor& mesh)
    {
        return MeshDescriptorCodec::Build(mesh);
    }

    bool ParseMeshDescriptorBlob(zen::Span<const std::byte> blob, MeshDescriptor& outMesh)
    {
        return MeshDescriptorCodec::Parse(blob, outMesh);
    }
}
