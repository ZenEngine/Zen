#include <ZnMesh/MeshTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
    namespace
    {
        [[nodiscard]] uint32_t NormalToElementIndex(size_t value) noexcept
        {
            ZEN_EXPECTS(value < kInvalidMeshElementIndex);
            return static_cast<uint32_t>(value);
        }

        struct MeshNormalsEdgeKey final
        {
            uint32_t point0{};
            uint32_t point1{};

            [[nodiscard]] bool operator==(const MeshNormalsEdgeKey& other) const noexcept
            {
                return point0 == other.point0 && point1 == other.point1;
            }
        };

        struct MeshNormalsEdgeKeyHash final
        {
            [[nodiscard]] size_t operator()(const MeshNormalsEdgeKey& key) const noexcept
            {
                uint64_t packed = (static_cast<uint64_t>(key.point0) << 32) | key.point1;
                packed ^= packed >> 33;
                packed *= 0xff51afd7ed558ccdull;
                packed ^= packed >> 33;
                return static_cast<size_t>(packed);
            }
        };

        [[nodiscard]] MeshNormalsEdgeKey MeshNormalsMakeEdgeKey(MeshPointId point0, MeshPointId point1) noexcept
        {
            uint32_t a = point0.GetValue();
            uint32_t b = point1.GetValue();
            if (b < a)
                std::swap(a, b);

            return MeshNormalsEdgeKey{ a, b };
        }

        [[nodiscard]] Vector3f NormalizeOrFallback(const Vector3f& value, const Vector3f& fallback) noexcept
        {
            if (value.LengthSquared() < 1e-12f)
                return fallback;

            return value.NormalizedUnsafe();
        }

        [[nodiscard]] Vector3f MeshNormalsComputePolygonNormal(const MeshPolygon& polygon, const std::vector<MeshPointId>& faceVertexPoints, const std::vector<Vector3f>& positions) noexcept
        {
            Vector3f normal{ 0.0f, 0.0f, 0.0f };
            const uint32_t first = polygon.firstFaceVertex.GetValue();

            for (uint32_t localIndex = 0; localIndex < polygon.faceVertexCount; ++localIndex)
            {
                const Vector3f& current = positions[faceVertexPoints[first + localIndex].GetValue()];
                const Vector3f& next = positions[faceVertexPoints[first + ((localIndex + 1) % polygon.faceVertexCount)].GetValue()];
                normal += Vector3f{
                    (current.GetY() - next.GetY()) * (current.GetZ() + next.GetZ()),
                    (current.GetZ() - next.GetZ()) * (current.GetX() + next.GetX()),
                    (current.GetX() - next.GetX()) * (current.GetY() + next.GetY())
                };
            }

            return NormalizeOrFallback(normal, Vector3f{ 0.0f, 1.0f, 0.0f });
        }

        [[nodiscard]] uint32_t FindLocalFaceVertexIndex(const MeshPolygon& polygon, MeshPointId point, const std::vector<MeshPointId>& faceVertexPoints) noexcept
        {
            const uint32_t first = polygon.firstFaceVertex.GetValue();
            for (uint32_t localIndex = 0; localIndex < polygon.faceVertexCount; ++localIndex)
            {
                if (faceVertexPoints[first + localIndex] == point)
                    return localIndex;
            }

            return kInvalidMeshElementIndex;
        }

        [[nodiscard]] bool ShouldSmoothAcrossEdge(const MeshPolygon& polygon0, const MeshPolygon& polygon1, const Vector3f& normal0, const Vector3f& normal1, const MeshNormalGenerationOptions& options, float cosCrease) noexcept
        {
            if (options.useSmoothingGroups)
            {
                // 明示的ハードエッジ指定は角度に関係なく平滑化しない(値 0 の smoothingGroup が
                // 「情報なし」なのか「明示 hard」なのかは smoothingMode で区別する)。
                if (polygon0.smoothingMode == MeshSmoothingMode::Hard || polygon1.smoothingMode == MeshSmoothingMode::Hard)
                    return false;

                if (polygon0.smoothingMode == MeshSmoothingMode::GroupMask && polygon1.smoothingMode == MeshSmoothingMode::GroupMask)
                    return (polygon0.smoothingGroup & polygon1.smoothingGroup) != 0;
            }

            return Vector3f::Dot(normal0, normal1) >= cosCrease;
        }

        /**
         * polygon が point に持つ角の内角(ラジアン)を返します。縮退角は 0。
         * 法線平均の重みに使う: 細長い三角形や分割密度の差で平均が偏るのを防ぐ
         * (等重みだと同一平面を細分しただけで法線が引っ張られる)。
         */
        [[nodiscard]] float CornerAngleAtPoint(const MeshPolygon& polygon, MeshPointId point, const std::vector<MeshPointId>& faceVertexPoints, const std::vector<Vector3f>& positions) noexcept
        {
            const uint32_t localIndex = FindLocalFaceVertexIndex(polygon, point, faceVertexPoints);
            if (localIndex == kInvalidMeshElementIndex)
                return 0.0f;

            const uint32_t count = polygon.faceVertexCount;
            const uint32_t first = polygon.firstFaceVertex.GetValue();
            const Vector3f& corner = positions[faceVertexPoints[first + localIndex].GetValue()];
            const Vector3f& previous = positions[faceVertexPoints[first + (localIndex + count - 1) % count].GetValue()];
            const Vector3f& next = positions[faceVertexPoints[first + (localIndex + 1) % count].GetValue()];
            const Vector3f toPrevious = previous - corner;
            const Vector3f toNext = next - corner;
            const float lengthSqProduct = toPrevious.LengthSquared() * toNext.LengthSquared();
            if (lengthSqProduct < 1e-24f)
                return 0.0f;

            const float cosAngle = std::clamp(Vector3f::Dot(toPrevious, toNext) / std::sqrt(lengthSqProduct), -1.0f, 1.0f);
            return std::acos(cosAngle);
        }

        void AddIncidentEdge(
            const MeshPolygon& polygon,
            uint32_t localFaceVertexIndex,
            uint32_t edgeOffset,
            const std::vector<MeshPointId>& faceVertexPoints,
            const std::unordered_map<MeshNormalsEdgeKey, uint32_t, MeshNormalsEdgeKeyHash>& edgeLookup,
            std::vector<uint32_t>& outEdges)
        {
            const uint32_t count = polygon.faceVertexCount;
            const uint32_t first = polygon.firstFaceVertex.GetValue();
            const uint32_t otherLocalIndex = edgeOffset == 0
                ? (localFaceVertexIndex + count - 1) % count
                : (localFaceVertexIndex + 1) % count;

            const MeshNormalsEdgeKey edgeKey = MeshNormalsMakeEdgeKey(faceVertexPoints[first + localFaceVertexIndex], faceVertexPoints[first + otherLocalIndex]);
            const auto found = edgeLookup.find(edgeKey);
            if (found != edgeLookup.end())
                outEdges.push_back(found->second);
        }

        void AddSoftConnectedPolygons(
            uint32_t polygonIndex,
            MeshPointId point,
            const MeshNormalGenerationOptions& options,
            float cosCrease,
            const std::vector<MeshPolygon>& polygons,
            const std::vector<MeshPointId>& faceVertexPoints,
            const std::vector<Vector3f>& polygonNormals,
            const std::unordered_map<MeshNormalsEdgeKey, uint32_t, MeshNormalsEdgeKeyHash>& edgeLookup,
            const std::vector<MeshEdgeConnectivity>& edgeConnectivity,
            const std::vector<MeshPolygonId>& polygonRefsByEdge,
            std::vector<uint32_t>& stack,
            std::vector<uint32_t>& edgeScratch,
            std::vector<uint32_t>& visitedPolygonStamps,
            uint32_t visitStamp)
        {
            const MeshPolygon& polygon = polygons[polygonIndex];
            const uint32_t localFaceVertexIndex = FindLocalFaceVertexIndex(polygon, point, faceVertexPoints);
            if (localFaceVertexIndex == kInvalidMeshElementIndex)
                return;

            edgeScratch.clear();
            AddIncidentEdge(polygon, localFaceVertexIndex, 0, faceVertexPoints, edgeLookup, edgeScratch);
            AddIncidentEdge(polygon, localFaceVertexIndex, 1, faceVertexPoints, edgeLookup, edgeScratch);

            for (uint32_t edgeIndex : edgeScratch)
            {
                const MeshEdgeConnectivity& edge = edgeConnectivity[edgeIndex];
                const uint32_t firstPolygon = edge.firstPolygon;
                const uint32_t endPolygon = firstPolygon + edge.polygonCount;

                for (uint32_t polygonRefIndex = firstPolygon; polygonRefIndex < endPolygon; ++polygonRefIndex)
                {
                    const uint32_t connectedPolygonIndex = polygonRefsByEdge[polygonRefIndex].GetValue();
                    if (connectedPolygonIndex == polygonIndex || visitedPolygonStamps[connectedPolygonIndex] == visitStamp)
                        continue;

                    const MeshPolygon& connectedPolygon = polygons[connectedPolygonIndex];
                    if (!ShouldSmoothAcrossEdge(polygon, connectedPolygon, polygonNormals[polygonIndex], polygonNormals[connectedPolygonIndex], options, cosCrease))
                        continue;

                    visitedPolygonStamps[connectedPolygonIndex] = visitStamp;
                    stack.push_back(connectedPolygonIndex);
                }
            }
        }
    }

    std::vector<Vector3f> MeshDescriptor::ComputePolygonNormals() const
    {
        std::vector<Vector3f> polygonNormals{};
        polygonNormals.reserve(_polygons.size());

        for (const MeshPolygon& polygon : _polygons)
            polygonNormals.push_back(MeshNormalsComputePolygonNormal(polygon, _faceVertexPoints, _pointPositions));

        return polygonNormals;
    }

    void MeshDescriptor::ComputeFaceVertexNormals(const MeshNormalGenerationOptions& options)
    {
        EnsureConnectivity();

        const std::vector<Vector3f> polygonNormals = ComputePolygonNormals();
        const float cosCrease = std::cos(options.creaseAngleThresholdRadians);

        std::unordered_map<MeshNormalsEdgeKey, uint32_t, MeshNormalsEdgeKeyHash> edgeLookup{};
        edgeLookup.reserve(_edges.size());
        for (uint32_t edgeIndex = 0; edgeIndex < static_cast<uint32_t>(_edges.size()); ++edgeIndex)
            edgeLookup.emplace(MeshNormalsMakeEdgeKey(_edges[edgeIndex].point0, _edges[edgeIndex].point1), edgeIndex);

        std::vector<uint32_t> visitedPolygonStamps(_polygons.size(), 0);
        std::vector<uint32_t> stack{};
        std::vector<uint32_t> edgeScratch{};
        stack.reserve(8);
        edgeScratch.reserve(2);

        uint32_t visitStamp = 0;
        for (uint32_t polygonIndex = 0; polygonIndex < static_cast<uint32_t>(_polygons.size()); ++polygonIndex)
        {
            const MeshPolygon& polygon = _polygons[polygonIndex];
            const uint32_t firstFaceVertex = polygon.firstFaceVertex.GetValue();

            for (uint32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygon.faceVertexCount; ++localFaceVertexIndex)
            {
                const uint32_t faceVertexIndex = firstFaceVertex + localFaceVertexIndex;
                const MeshPointId point = _faceVertexPoints[faceVertexIndex];

                ++visitStamp;
                if (visitStamp == 0)
                {
                    std::fill(visitedPolygonStamps.begin(), visitedPolygonStamps.end(), 0);
                    visitStamp = 1;
                }

                Vector3f normalSum{ 0.0f, 0.0f, 0.0f };
                visitedPolygonStamps[polygonIndex] = visitStamp;
                stack.clear();
                stack.push_back(polygonIndex);

                while (!stack.empty())
                {
                    const uint32_t currentPolygonIndex = stack.back();
                    stack.pop_back();

                    // corner angle weighting: この point に持つ内角で面法線を重み付けする。
                    normalSum += polygonNormals[currentPolygonIndex]
                        * CornerAngleAtPoint(_polygons[currentPolygonIndex], point, _faceVertexPoints, _pointPositions);
                    AddSoftConnectedPolygons(
                        currentPolygonIndex,
                        point,
                        options,
                        cosCrease,
                        _polygons,
                        _faceVertexPoints,
                        polygonNormals,
                        edgeLookup,
                        _edgeConnectivity,
                        _polygonRefsByEdge,
                        stack,
                        edgeScratch,
                        visitedPolygonStamps,
                        visitStamp);
                }

                SetFaceVertexNormal(MeshFaceVertexId{ NormalToElementIndex(faceVertexIndex) }, NormalizeOrFallback(normalSum, polygonNormals[polygonIndex]));
            }
        }
    }
}
