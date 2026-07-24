#include <ZnMesh/MeshTypes.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshDescriptor.h>
#include <ZnCore/Containers/Span.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <unordered_map>
#include <vector>

namespace zen
{
    namespace
    {
        [[nodiscard]] uint32_t ConnectivityToElementIndex(size_t value) noexcept
        {
            ZEN_EXPECTS(value < kInvalidMeshElementIndex);
            return static_cast<uint32_t>(value);
        }

        [[nodiscard]] bool ConnectivityIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }

        struct EdgeKey final
        {
            uint32_t point0{};
            uint32_t point1{};

            [[nodiscard]] bool operator==(const EdgeKey& other) const noexcept
            {
                return point0 == other.point0 && point1 == other.point1;
            }
        };

        struct EdgeKeyHash final
        {
            [[nodiscard]] size_t operator()(const EdgeKey& key) const noexcept
            {
                uint64_t packed = (static_cast<uint64_t>(key.point0) << 32) | key.point1;
                packed ^= packed >> 33;
                packed *= 0xff51afd7ed558ccdull;
                packed ^= packed >> 33;
                return static_cast<size_t>(packed);
            }
        };

        [[nodiscard]] EdgeKey MakeEdgeKey(MeshPointId point0, MeshPointId point1) noexcept
        {
            uint32_t a = point0.GetValue();
            uint32_t b = point1.GetValue();
            if (b < a)
                std::swap(a, b);

            return EdgeKey{ a, b };
        }
    }

    void MeshDescriptor::InvalidateConnectivity()
    {
        _connectivityDirty = true;

        if (_edges.empty() && _edgeConnectivity.empty() && _faceVertexRefsByEdge.empty() && _polygonRefsByEdge.empty() && _faceVertexRefsByPoint.empty())
            return;

        _edges.clear();
        _edgeConnectivity.clear();
        _faceVertexRefsByEdge.clear();
        _polygonRefsByEdge.clear();
        _faceVertexRefsByPoint.clear();
        std::fill(_pointConnectivity.begin(), _pointConnectivity.end(), MeshPointConnectivity{});
    }

    void MeshDescriptor::RebuildConnectivity()
    {
        RebuildEdges();
        RebuildPointConnectivity();
        _connectivityDirty = false;
    }

    void MeshDescriptor::EnsureConnectivity() const
    {
        if (_connectivityDirty)
            const_cast<MeshDescriptor*>(this)->RebuildConnectivity();
    }

    void MeshDescriptor::RebuildEdges()
    {
        _edges.clear();
        _edgeConnectivity.clear();
        _faceVertexRefsByEdge.clear();
        _polygonRefsByEdge.clear();

        std::unordered_map<EdgeKey, uint32_t, EdgeKeyHash> edgeLookup{};
        edgeLookup.reserve(_faceVertexPoints.size());

        std::vector<std::vector<MeshFaceVertexId>> connectedFaceVertices{};
        std::vector<std::vector<MeshPolygonId>> connectedPolygons{};

        for (uint32_t polygonIndex = 0; polygonIndex < static_cast<uint32_t>(_polygons.size()); ++polygonIndex)
        {
            const MeshPolygon& polygon = _polygons[polygonIndex];
            if (polygon.faceVertexCount < 2)
                continue;

            for (uint32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygon.faceVertexCount; ++localFaceVertexIndex)
            {
                MeshFaceVertexId faceVertex{ polygon.firstFaceVertex.GetValue() + localFaceVertexIndex };
                MeshFaceVertexId nextFaceVertex{ polygon.firstFaceVertex.GetValue() + ((localFaceVertexIndex + 1) % polygon.faceVertexCount) };
                if (!ConnectivityIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()) || !ConnectivityIsValidIndex(nextFaceVertex.GetValue(), _faceVertexPoints.size()))
                    continue;

                EdgeKey key = MakeEdgeKey(_faceVertexPoints[faceVertex.GetValue()], _faceVertexPoints[nextFaceVertex.GetValue()]);

                auto found = edgeLookup.find(key);
                uint32_t edgeIndex{};
                if (found == edgeLookup.end())
                {
                    edgeIndex = ConnectivityToElementIndex(_edges.size());
                    edgeLookup.emplace(key, edgeIndex);

                    MeshEdge& edge = _edges.emplace_back();
                    edge.point0 = MeshPointId{ key.point0 };
                    edge.point1 = MeshPointId{ key.point1 };

                    connectedFaceVertices.emplace_back();
                    connectedPolygons.emplace_back();
                }
                else
                {
                    edgeIndex = found->second;
                }

                connectedFaceVertices[edgeIndex].push_back(faceVertex);

                // 同じポリゴンが既に登録されていなければ追加
                std::vector<MeshPolygonId>& polys = connectedPolygons[edgeIndex];
                MeshPolygonId polygonId{ polygonIndex };
                if (polys.empty() || polys.back() != polygonId)
                    polys.push_back(polygonId);
            }
        }

        _edgeConnectivity.resize(_edges.size());
        for (size_t edgeIndex = 0; edgeIndex < _edges.size(); ++edgeIndex)
        {
            MeshEdgeConnectivity& conn = _edgeConnectivity[edgeIndex];

            const std::vector<MeshFaceVertexId>& faceVertices = connectedFaceVertices[edgeIndex];
            conn.firstFaceVertex = ConnectivityToElementIndex(_faceVertexRefsByEdge.size());
            conn.faceVertexCount = ConnectivityToElementIndex(faceVertices.size());
            _faceVertexRefsByEdge.insert(_faceVertexRefsByEdge.end(), faceVertices.begin(), faceVertices.end());

            const std::vector<MeshPolygonId>& polys = connectedPolygons[edgeIndex];
            conn.firstPolygon = ConnectivityToElementIndex(_polygonRefsByEdge.size());
            conn.polygonCount = ConnectivityToElementIndex(polys.size());
            _polygonRefsByEdge.insert(_polygonRefsByEdge.end(), polys.begin(), polys.end());
        }
    }

    void MeshDescriptor::RebuildPointConnectivity()
    {
        _faceVertexRefsByPoint.clear();
        std::fill(_pointConnectivity.begin(), _pointConnectivity.end(), MeshPointConnectivity{});

        std::vector<std::vector<MeshFaceVertexId>> connectedFaceVertices{};
        connectedFaceVertices.resize(_pointPositions.size());

        for (size_t faceVertexIndex = 0; faceVertexIndex < _faceVertexPoints.size(); ++faceVertexIndex)
        {
            MeshPointId point = _faceVertexPoints[faceVertexIndex];
            if (ConnectivityIsValidIndex(point.GetValue(), _pointPositions.size()))
                connectedFaceVertices[point.GetValue()].push_back(MeshFaceVertexId{ ConnectivityToElementIndex(faceVertexIndex) });
        }

        for (size_t pointIndex = 0; pointIndex < connectedFaceVertices.size(); ++pointIndex)
        {
            MeshPointConnectivity& connectivity = _pointConnectivity[pointIndex];
            const std::vector<MeshFaceVertexId>& faceVertices = connectedFaceVertices[pointIndex];
            connectivity.firstConnectedFaceVertex = ConnectivityToElementIndex(_faceVertexRefsByPoint.size());
            connectivity.connectedFaceVertexCount = ConnectivityToElementIndex(faceVertices.size());
            _faceVertexRefsByPoint.insert(_faceVertexRefsByPoint.end(), faceVertices.begin(), faceVertices.end());
        }
    }

    zen::Span<const MeshFaceVertexId> MeshDescriptor::GetEdgeFaceVertices(MeshEdgeId edgeId) const
    {
        EnsureConnectivity();
        ZEN_EXPECTS(ConnectivityIsValidIndex(edgeId.GetValue(), _edgeConnectivity.size()));
        const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeId.GetValue()];
        if (conn.faceVertexCount == 0)
            return {};

        return zen::Span<const MeshFaceVertexId>{ _faceVertexRefsByEdge.data() + conn.firstFaceVertex, conn.faceVertexCount };
    }

    zen::Span<const MeshPolygonId> MeshDescriptor::GetEdgePolygons(MeshEdgeId edgeId) const
    {
        EnsureConnectivity();
        ZEN_EXPECTS(ConnectivityIsValidIndex(edgeId.GetValue(), _edgeConnectivity.size()));
        const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeId.GetValue()];
        if (conn.polygonCount == 0)
            return {};

        return zen::Span<const MeshPolygonId>{ _polygonRefsByEdge.data() + conn.firstPolygon, conn.polygonCount };
    }

    zen::Span<const MeshFaceVertexId> MeshDescriptor::GetPointFaceVertices(MeshPointId point) const
    {
        EnsureConnectivity();
        ZEN_EXPECTS(ConnectivityIsValidIndex(point.GetValue(), _pointConnectivity.size()));
        const MeshPointConnectivity& connectivity = _pointConnectivity[point.GetValue()];
        if (connectivity.connectedFaceVertexCount == 0)
            return {};

        return zen::Span<const MeshFaceVertexId>{ _faceVertexRefsByPoint.data() + connectivity.firstConnectedFaceVertex, connectivity.connectedFaceVertexCount };
    }
}
