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
        _edgesDirty = true;
        _pointConnectivityDirty = true;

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
        _edgesDirty = false;
        _pointConnectivityDirty = false;
    }

    void MeshDescriptor::EnsureConnectivity() const
    {
        EnsureEdges();
        EnsurePointConnectivity();
    }

    void MeshDescriptor::EnsureEdges() const
    {
        // 遅延再構築(const からのキャッシュ書き換え)は単一スレッド前提。並列 const 読みの前には
        // RebuildConnectivity() で確定しておくこと(ヘッダのクラスコメント参照)。
        if (_edgesDirty)
        {
            MeshDescriptor* self = const_cast<MeshDescriptor*>(this);
            self->RebuildEdges();
            self->_edgesDirty = false;
        }
    }

    void MeshDescriptor::EnsurePointConnectivity() const
    {
        if (_pointConnectivityDirty)
        {
            MeshDescriptor* self = const_cast<MeshDescriptor*>(this);
            self->RebuildPointConnectivity();
            self->_pointConnectivityDirty = false;
        }
    }

    void MeshDescriptor::RebuildEdges()
    {
        _edges.clear();
        _edgeConnectivity.clear();
        _faceVertexRefsByEdge.clear();
        _polygonRefsByEdge.clear();

        std::unordered_map<EdgeKey, uint32_t, EdgeKeyHash> edgeLookup{};
        edgeLookup.reserve(_faceVertexPoints.size());

        // 二段階 CSR: エッジごとに std::vector を作ると数百万要素で小規模 heap allocation が
        // 支配的になるため、1 パス目で参照数だけ数え、prefix sum で範囲を確定してから
        // 2 パス目で flat 配列へ一括書き込みする。corner→edge の対応は 1 パス目で記録して再利用。
        std::vector<uint32_t> cornerEdges{};
        cornerEdges.reserve(_faceVertexPoints.size());
        std::vector<uint32_t> faceVertexCounts{}; // edge ごとの接続 faceVertex 数 → 2 パス目でカーソルに再利用
        std::vector<uint32_t> polygonCounts{};    // edge ごとの接続 polygon 数(重複なし) → 同上
        std::vector<uint32_t> lastPolygonByEdge{}; // 同一 polygon の重複登録防止(polygon は連続に巡回される)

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

                    faceVertexCounts.push_back(0);
                    polygonCounts.push_back(0);
                    lastPolygonByEdge.push_back(kInvalidMeshElementIndex);
                }
                else
                {
                    edgeIndex = found->second;
                }

                cornerEdges.push_back(edgeIndex);
                ++faceVertexCounts[edgeIndex];
                if (lastPolygonByEdge[edgeIndex] != polygonIndex)
                {
                    ++polygonCounts[edgeIndex];
                    lastPolygonByEdge[edgeIndex] = polygonIndex;
                }
            }
        }

        // prefix sum で範囲確定
        _edgeConnectivity.resize(_edges.size());
        size_t faceVertexRefTotal = 0;
        size_t polygonRefTotal = 0;
        for (size_t edgeIndex = 0; edgeIndex < _edges.size(); ++edgeIndex)
        {
            MeshEdgeConnectivity& conn = _edgeConnectivity[edgeIndex];
            conn.firstFaceVertex = ConnectivityToElementIndex(faceVertexRefTotal);
            conn.faceVertexCount = faceVertexCounts[edgeIndex];
            faceVertexRefTotal += faceVertexCounts[edgeIndex];
            conn.firstPolygon = ConnectivityToElementIndex(polygonRefTotal);
            conn.polygonCount = polygonCounts[edgeIndex];
            polygonRefTotal += polygonCounts[edgeIndex];
        }
        _faceVertexRefsByEdge.resize(faceVertexRefTotal);
        _polygonRefsByEdge.resize(polygonRefTotal);

        // 2 パス目: カーソル書き込み(counts はカーソルとして再利用)
        std::fill(faceVertexCounts.begin(), faceVertexCounts.end(), 0u);
        std::fill(polygonCounts.begin(), polygonCounts.end(), 0u);
        std::fill(lastPolygonByEdge.begin(), lastPolygonByEdge.end(), kInvalidMeshElementIndex);
        size_t cornerCursor = 0;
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

                const uint32_t edgeIndex = cornerEdges[cornerCursor++];
                const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeIndex];
                _faceVertexRefsByEdge[conn.firstFaceVertex + faceVertexCounts[edgeIndex]++] = faceVertex;
                if (lastPolygonByEdge[edgeIndex] != polygonIndex)
                {
                    _polygonRefsByEdge[conn.firstPolygon + polygonCounts[edgeIndex]++] = MeshPolygonId{ polygonIndex };
                    lastPolygonByEdge[edgeIndex] = polygonIndex;
                }
            }
        }
    }

    void MeshDescriptor::RebuildPointConnectivity()
    {
        _faceVertexRefsByPoint.clear();
        std::fill(_pointConnectivity.begin(), _pointConnectivity.end(), MeshPointConnectivity{});

        // 二段階 CSR(RebuildEdges と同じ理由): count → prefix sum → flat 書き込み。
        std::vector<uint32_t> counts(_pointPositions.size(), 0u);
        for (size_t faceVertexIndex = 0; faceVertexIndex < _faceVertexPoints.size(); ++faceVertexIndex)
        {
            MeshPointId point = _faceVertexPoints[faceVertexIndex];
            if (ConnectivityIsValidIndex(point.GetValue(), _pointPositions.size()))
                ++counts[point.GetValue()];
        }

        size_t refTotal = 0;
        for (size_t pointIndex = 0; pointIndex < counts.size(); ++pointIndex)
        {
            MeshPointConnectivity& connectivity = _pointConnectivity[pointIndex];
            connectivity.firstConnectedFaceVertex = ConnectivityToElementIndex(refTotal);
            connectivity.connectedFaceVertexCount = counts[pointIndex];
            refTotal += counts[pointIndex];
        }
        _faceVertexRefsByPoint.resize(refTotal);

        std::fill(counts.begin(), counts.end(), 0u);
        for (size_t faceVertexIndex = 0; faceVertexIndex < _faceVertexPoints.size(); ++faceVertexIndex)
        {
            MeshPointId point = _faceVertexPoints[faceVertexIndex];
            if (!ConnectivityIsValidIndex(point.GetValue(), _pointPositions.size()))
                continue;
            const MeshPointConnectivity& connectivity = _pointConnectivity[point.GetValue()];
            _faceVertexRefsByPoint[connectivity.firstConnectedFaceVertex + counts[point.GetValue()]++] =
                MeshFaceVertexId{ ConnectivityToElementIndex(faceVertexIndex) };
        }
    }

    zen::Span<const MeshFaceVertexId> MeshDescriptor::GetEdgeFaceVertices(MeshEdgeId edgeId) const
    {
        EnsureEdges();
        ZEN_EXPECTS(ConnectivityIsValidIndex(edgeId.GetValue(), _edgeConnectivity.size()));
        const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeId.GetValue()];
        if (conn.faceVertexCount == 0)
            return {};

        return zen::Span<const MeshFaceVertexId>{ _faceVertexRefsByEdge.data() + conn.firstFaceVertex, conn.faceVertexCount };
    }

    zen::Span<const MeshPolygonId> MeshDescriptor::GetEdgePolygons(MeshEdgeId edgeId) const
    {
        EnsureEdges();
        ZEN_EXPECTS(ConnectivityIsValidIndex(edgeId.GetValue(), _edgeConnectivity.size()));
        const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeId.GetValue()];
        if (conn.polygonCount == 0)
            return {};

        return zen::Span<const MeshPolygonId>{ _polygonRefsByEdge.data() + conn.firstPolygon, conn.polygonCount };
    }

    zen::Span<const MeshFaceVertexId> MeshDescriptor::GetPointFaceVertices(MeshPointId point) const
    {
        EnsurePointConnectivity();
        ZEN_EXPECTS(ConnectivityIsValidIndex(point.GetValue(), _pointConnectivity.size()));
        const MeshPointConnectivity& connectivity = _pointConnectivity[point.GetValue()];
        if (connectivity.connectedFaceVertexCount == 0)
            return {};

        return zen::Span<const MeshFaceVertexId>{ _faceVertexRefsByPoint.data() + connectivity.firstConnectedFaceVertex, connectivity.connectedFaceVertexCount };
    }
}
