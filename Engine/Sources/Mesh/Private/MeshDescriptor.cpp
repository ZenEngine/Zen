#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>

#include <array>

namespace zen
{
    namespace
    {
        [[nodiscard]] uint32_t DescriptorToElementIndex(size_t value) noexcept
        {
            ZEN_EXPECTS(value < kInvalidMeshElementIndex);
            return static_cast<uint32_t>(value);
        }

        [[nodiscard]] bool DescriptorIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }

        [[nodiscard]] MeshTriangle MakeDescriptorTriangle(MeshFaceVertexId faceVertex0, MeshFaceVertexId faceVertex1, MeshFaceVertexId faceVertex2, MeshWindingOrder winding) noexcept
        {
            if (winding == MeshWindingOrder::CounterClockwise)
                return MeshTriangle{ faceVertex0, faceVertex1, faceVertex2 };

            return MeshTriangle{ faceVertex0, faceVertex2, faceVertex1 };
        }
    }

    void MeshDescriptor::Clear()
    {
        _pointPositions.clear();
        _faceVertexPoints.clear();
        _polygons.clear();
        _edges.clear();
        _faceVertexRefsByEdge.clear();
        _polygonGroups.clear();
        _pointConnectivity.clear();
        _faceVertexRefsByPoint.clear();
        _pointAttributes.Clear();
        _faceVertexAttributes.Clear();
        _connectivityDirty = false;
    }

    void MeshDescriptor::Reserve(size_t pointCapacity, size_t polygonCapacity, size_t faceVertexCapacity)
    {
        _pointPositions.reserve(pointCapacity);
        _faceVertexPoints.reserve(faceVertexCapacity);
        _polygons.reserve(polygonCapacity);
        _pointConnectivity.reserve(pointCapacity);
        _faceVertexRefsByPoint.reserve(faceVertexCapacity);
        _pointAttributes.Reserve(pointCapacity);
        _faceVertexAttributes.Reserve(faceVertexCapacity);
    }

    MeshPointId MeshDescriptor::AddPoint(const Vector3f& position)
    {
        MeshPointId point{ DescriptorToElementIndex(_pointPositions.size()) };
        _pointPositions.push_back(position);
        _pointConnectivity.emplace_back();
        _pointAttributes.PushPoint();
        return point;
    }

    void MeshDescriptor::SetPointPosition(MeshPointId point, const Vector3f& position)
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()));
        _pointPositions[point.GetValue()] = position;
    }

    const Vector3f& MeshDescriptor::GetPointPosition(MeshPointId point) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()));
        return _pointPositions[point.GetValue()];
    }

    MeshPolygonGroupId MeshDescriptor::AddPolygonGroup(std::string_view name, uint32_t importedMaterialIndex)
    {
        MeshPolygonGroupId polygonGroup{ DescriptorToElementIndex(_polygonGroups.size()) };
        MeshPolygonGroup& group = _polygonGroups.emplace_back();
        group.name = name;
        group.importedMaterialIndex = importedMaterialIndex;
        return polygonGroup;
    }

    MeshPolygonId MeshDescriptor::AddPolygon(std::span<const MeshPointId> points, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        if (points.size() < 3)
            return MeshPolygonId::Invalid();

        if (polygonGroup.IsValid() && !DescriptorIsValidIndex(polygonGroup.GetValue(), _polygonGroups.size()))
            return MeshPolygonId::Invalid();

        for (MeshPointId point : points)
        {
            if (!DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()))
                return MeshPolygonId::Invalid();
        }

        InvalidateConnectivity();

        MeshPolygonId polygonId{ DescriptorToElementIndex(_polygons.size()) };
        MeshFaceVertexId firstFaceVertex{ DescriptorToElementIndex(_faceVertexPoints.size()) };

        MeshPolygon& polygon = _polygons.emplace_back();
        polygon.firstFaceVertex = firstFaceVertex;
        polygon.faceVertexCount = DescriptorToElementIndex(points.size());
        polygon.polygonGroup = polygonGroup;
        polygon.smoothingGroup = smoothingGroup;

        _faceVertexPoints.insert(_faceVertexPoints.end(), points.begin(), points.end());
        for (size_t faceVertexIndex = 0; faceVertexIndex < points.size(); ++faceVertexIndex)
        {
            (void)faceVertexIndex;
            _faceVertexAttributes.PushFaceVertex();
        }

        return polygonId;
    }

    MeshPolygonId MeshDescriptor::AddPolygon(std::initializer_list<MeshPointId> points, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        return AddPolygon(std::span<const MeshPointId>{ points.begin(), points.size() }, polygonGroup, smoothingGroup);
    }

    MeshPolygonId MeshDescriptor::AddTriangle(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        std::array<MeshPointId, 3> points{ point0, point1, point2 };
        return AddPolygon(points, polygonGroup, smoothingGroup);
    }

    MeshPolygonId MeshDescriptor::AddQuad(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPointId point3, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        std::array<MeshPointId, 4> points{ point0, point1, point2, point3 };
        return AddPolygon(points, polygonGroup, smoothingGroup);
    }

    void MeshDescriptor::AppendTriangles(std::vector<MeshTriangle>& outTriangles, MeshWindingOrder winding) const
    {
        outTriangles.reserve(outTriangles.size() + GetTriangleCount());

        for (const MeshPolygon& polygon : _polygons)
        {
            if (polygon.faceVertexCount < 3)
                continue;

            MeshFaceVertexId firstFaceVertex = polygon.firstFaceVertex;
            for (uint32_t localFaceVertexIndex = 1; localFaceVertexIndex + 1 < polygon.faceVertexCount; ++localFaceVertexIndex)
            {
                MeshFaceVertexId faceVertex1{ firstFaceVertex.GetValue() + localFaceVertexIndex };
                MeshFaceVertexId faceVertex2{ firstFaceVertex.GetValue() + localFaceVertexIndex + 1 };

                outTriangles.push_back(MakeDescriptorTriangle(firstFaceVertex, faceVertex1, faceVertex2, winding));
            }
        }
    }

    std::vector<MeshTriangle> MeshDescriptor::BuildTriangles(MeshWindingOrder winding) const
    {
        std::vector<MeshTriangle> triangles{};
        AppendTriangles(triangles, winding);
        return triangles;
    }

    void MeshDescriptor::AppendTriangleFaceVertexIndices(std::vector<MeshFaceVertexId>& outIndices, MeshWindingOrder winding) const
    {
        outIndices.reserve(outIndices.size() + GetTriangleCount() * 3);

        for (const MeshTriangle& triangle : BuildTriangles(winding))
        {
            outIndices.push_back(triangle.faceVertex0);
            outIndices.push_back(triangle.faceVertex1);
            outIndices.push_back(triangle.faceVertex2);
        }
    }

    std::vector<MeshFaceVertexId> MeshDescriptor::BuildTriangleFaceVertexIndexBuffer(MeshWindingOrder winding) const
    {
        std::vector<MeshFaceVertexId> indices{};
        AppendTriangleFaceVertexIndices(indices, winding);
        return indices;
    }

    size_t MeshDescriptor::GetTriangleCount() const noexcept
    {
        size_t triangleCount = 0;
        for (const MeshPolygon& polygon : _polygons)
        {
            if (polygon.faceVertexCount >= 3)
                triangleCount += polygon.faceVertexCount - 2;
        }
        return triangleCount;
    }

    size_t MeshDescriptor::GetEdgeCount() const
    {
        EnsureConnectivity();
        return _edges.size();
    }

    std::span<const MeshEdge> MeshDescriptor::GetEdges() const
    {
        EnsureConnectivity();
        return std::span<const MeshEdge>{ _edges.data(), _edges.size() };
    }

    std::span<const MeshPointConnectivity> MeshDescriptor::GetPointConnectivity() const
    {
        EnsureConnectivity();
        return std::span<const MeshPointConnectivity>{ _pointConnectivity.data(), _pointConnectivity.size() };
    }

    MeshPointId MeshDescriptor::GetFaceVertexPoint(MeshFaceVertexId faceVertex) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        return _faceVertexPoints[faceVertex.GetValue()];
    }

    const MeshPolygon& MeshDescriptor::GetPolygon(MeshPolygonId polygon) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(polygon.GetValue(), _polygons.size()));
        return _polygons[polygon.GetValue()];
    }

    const MeshEdge& MeshDescriptor::GetEdge(MeshEdgeId edge) const
    {
        EnsureConnectivity();
        ZEN_EXPECTS(DescriptorIsValidIndex(edge.GetValue(), _edges.size()));
        return _edges[edge.GetValue()];
    }

    const MeshPolygonGroup& MeshDescriptor::GetPolygonGroup(MeshPolygonGroupId polygonGroup) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(polygonGroup.GetValue(), _polygonGroups.size()));
        return _polygonGroups[polygonGroup.GetValue()];
    }

    MeshFaceVertexId MeshDescriptor::GetPolygonFaceVertexId(MeshPolygonId polygonId, uint32_t localFaceVertexIndex) const noexcept
    {
        const MeshPolygon& polygon = GetPolygon(polygonId);
        ZEN_EXPECTS(localFaceVertexIndex < polygon.faceVertexCount);
        return MeshFaceVertexId{ polygon.firstFaceVertex.GetValue() + localFaceVertexIndex };
    }

    std::span<const MeshPointId> MeshDescriptor::GetPolygonFaceVertexPoints(MeshPolygonId polygonId) const noexcept
    {
        const MeshPolygon& polygon = GetPolygon(polygonId);
        return std::span<const MeshPointId>{ _faceVertexPoints.data() + polygon.firstFaceVertex.GetValue(), polygon.faceVertexCount };
    }
}
