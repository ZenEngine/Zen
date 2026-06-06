#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <unordered_map>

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

        if (_edges.empty() && _faceVertexRefsByEdge.empty() && _faceVertexRefsByPoint.empty())
            return;

        _edges.clear();
        _faceVertexRefsByEdge.clear();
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
        _faceVertexRefsByEdge.clear();

        std::unordered_map<EdgeKey, uint32_t, EdgeKeyHash> edgeLookup{};
        edgeLookup.reserve(_faceVertexPoints.size());

        std::vector<std::vector<MeshFaceVertexId>> connectedFaceVertices{};

        for (const MeshPolygon& polygon : _polygons)
        {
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
                    edge.firstConnectedFaceVertex = 0;
                    edge.connectedFaceVertexCount = 0;

                    connectedFaceVertices.emplace_back();
                }
                else
                {
                    edgeIndex = found->second;
                }

                connectedFaceVertices[edgeIndex].push_back(faceVertex);
            }
        }

        for (size_t edgeIndex = 0; edgeIndex < _edges.size(); ++edgeIndex)
        {
            MeshEdge& edge = _edges[edgeIndex];
            const std::vector<MeshFaceVertexId>& faceVertices = connectedFaceVertices[edgeIndex];

            edge.firstConnectedFaceVertex = ConnectivityToElementIndex(_faceVertexRefsByEdge.size());
            edge.connectedFaceVertexCount = ConnectivityToElementIndex(faceVertices.size());
            _faceVertexRefsByEdge.insert(_faceVertexRefsByEdge.end(), faceVertices.begin(), faceVertices.end());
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

    std::span<const MeshFaceVertexId> MeshDescriptor::GetEdgeFaceVertices(MeshEdgeId edgeId) const
    {
        EnsureConnectivity();
        const MeshEdge& edge = GetEdge(edgeId);
        if (edge.connectedFaceVertexCount == 0)
            return {};

        return std::span<const MeshFaceVertexId>{ _faceVertexRefsByEdge.data() + edge.firstConnectedFaceVertex, edge.connectedFaceVertexCount };
    }

    std::span<const MeshFaceVertexId> MeshDescriptor::GetPointFaceVertices(MeshPointId point) const
    {
        EnsureConnectivity();
        ZEN_EXPECTS(ConnectivityIsValidIndex(point.GetValue(), _pointConnectivity.size()));
        const MeshPointConnectivity& connectivity = _pointConnectivity[point.GetValue()];
        if (connectivity.connectedFaceVertexCount == 0)
            return {};

        return std::span<const MeshFaceVertexId>{ _faceVertexRefsByPoint.data() + connectivity.firstConnectedFaceVertex, connectivity.connectedFaceVertexCount };
    }
}
