#pragma once

#include <ZnMesh/MeshElements.h>

#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace zen
{
    class MeshDescriptor final
    {
    public:
        void Clear();
        void Reserve(size_t pointCapacity, size_t polygonCapacity, size_t faceVertexCapacity);

        [[nodiscard]] MeshPointId AddPoint(const Vector3f& position);
        void SetPointPosition(MeshPointId point, const Vector3f& position);
        [[nodiscard]] const Vector3f& GetPointPosition(MeshPointId point) const noexcept;

        void SetPointSourceIndex(MeshPointId point, uint32_t sourceIndex);

        [[nodiscard]] bool HasPointSourceIndex(MeshPointId point) const noexcept;

        [[nodiscard]] uint32_t GetPointSourceIndex(MeshPointId point) const noexcept;

        [[nodiscard]] MeshPolygonGroupId AddPolygonGroup(std::string_view name, uint32_t importedMaterialIndex = kInvalidMeshElementIndex);
        [[nodiscard]] MeshPolygonId AddPolygon(std::span<const MeshPointId> points, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);
        [[nodiscard]] MeshPolygonId AddPolygon(std::initializer_list<MeshPointId> points, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);
        [[nodiscard]] MeshPolygonId AddTriangle(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);
        [[nodiscard]] MeshPolygonId AddQuad(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPointId point3, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);

        void RebuildConnectivity();
        void AppendTriangles(std::vector<MeshTriangle>& outTriangles, MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;
        [[nodiscard]] std::vector<MeshTriangle> BuildTriangles(MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;
        void AppendTriangleFaceVertexIndices(std::vector<MeshFaceVertexId>& outIndices, MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;
        [[nodiscard]] std::vector<MeshFaceVertexId> BuildTriangleFaceVertexIndexBuffer(MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;

        [[nodiscard]] bool Validate(std::vector<MeshValidationIssue>* outIssues = nullptr, const MeshValidationOptions& options = MeshValidationOptions{}) const;

        [[nodiscard]] size_t GetPointCount() const noexcept { return _pointPositions.size(); }
        [[nodiscard]] size_t GetFaceVertexCount() const noexcept { return _faceVertexPoints.size(); }
        [[nodiscard]] size_t GetPolygonCount() const noexcept { return _polygons.size(); }
        [[nodiscard]] size_t GetEdgeCount() const;
        [[nodiscard]] size_t GetPolygonGroupCount() const noexcept { return _polygonGroups.size(); }
        [[nodiscard]] size_t GetTriangleCount() const noexcept;

        [[nodiscard]] std::span<const Vector3f> GetPointPositions() const noexcept { return std::span<const Vector3f>{ _pointPositions.data(), _pointPositions.size() }; }
        [[nodiscard]] std::span<Vector3f> GetPointPositions() noexcept { return std::span<Vector3f>{ _pointPositions.data(), _pointPositions.size() }; }
        [[nodiscard]] std::span<const MeshPointId> GetFaceVertexPoints() const noexcept { return std::span<const MeshPointId>{ _faceVertexPoints.data(), _faceVertexPoints.size() }; }
        [[nodiscard]] std::span<const MeshPolygon> GetPolygons() const noexcept { return std::span<const MeshPolygon>{ _polygons.data(), _polygons.size() }; }
        [[nodiscard]] std::span<const MeshEdge> GetEdges() const;
        [[nodiscard]] std::span<const MeshPolygonGroup> GetPolygonGroups() const noexcept { return std::span<const MeshPolygonGroup>{ _polygonGroups.data(), _polygonGroups.size() }; }
        [[nodiscard]] std::span<const MeshPointConnectivity> GetPointConnectivity() const;

        [[nodiscard]] MeshPointId GetFaceVertexPoint(MeshFaceVertexId faceVertex) const noexcept;
        [[nodiscard]] const MeshPolygon& GetPolygon(MeshPolygonId polygon) const noexcept;
        [[nodiscard]] const MeshEdge& GetEdge(MeshEdgeId edge) const;
        [[nodiscard]] const MeshPolygonGroup& GetPolygonGroup(MeshPolygonGroupId polygonGroup) const noexcept;

        [[nodiscard]] MeshFaceVertexId GetPolygonFaceVertexId(MeshPolygonId polygon, uint32_t localFaceVertexIndex) const noexcept;
        [[nodiscard]] std::span<const MeshPointId> GetPolygonFaceVertexPoints(MeshPolygonId polygon) const noexcept;
        [[nodiscard]] std::span<const MeshFaceVertexId> GetEdgeFaceVertices(MeshEdgeId edge) const;
        [[nodiscard]] std::span<const MeshFaceVertexId> GetPointFaceVertices(MeshPointId point) const;

        void SetFaceVertexNormal(MeshFaceVertexId faceVertex, const Vector3f& normal);
        void SetFaceVertexTangent(MeshFaceVertexId faceVertex, const Vector3f& tangent);
        void SetFaceVertexBitangent(MeshFaceVertexId faceVertex, const Vector3f& bitangent);
        void SetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel, const MeshTexCoord2f& texCoord);
        void SetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel, const LinearColor& color);

        void SetPolygonFaceVertexNormal(MeshPolygonId polygon, uint32_t localFaceVertexIndex, const Vector3f& normal);
        void SetPolygonFaceVertexTexCoord(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const MeshTexCoord2f& texCoord);
        void SetPolygonFaceVertexColor(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const LinearColor& color);

        [[nodiscard]] bool HasFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept;
        [[nodiscard]] bool HasFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;
        [[nodiscard]] bool HasFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;

        [[nodiscard]] const Vector3f& GetFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept;
        [[nodiscard]] const MeshTexCoord2f& GetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;
        [[nodiscard]] const LinearColor& GetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;

        [[nodiscard]] MeshFaceVertexAttributes& FaceVertexAttributes() noexcept { return _faceVertexAttributes; }
        [[nodiscard]] const MeshFaceVertexAttributes& FaceVertexAttributes() const noexcept { return _faceVertexAttributes; }
        [[nodiscard]] MeshPointAttributes& PointAttributes() noexcept { return _pointAttributes; }
        [[nodiscard]] const MeshPointAttributes& PointAttributes() const noexcept { return _pointAttributes; }

    private:
        void InvalidateConnectivity();
        void EnsureConnectivity() const;
        void RebuildEdges();
        void RebuildPointConnectivity();

        std::vector<Vector3f> _pointPositions{};
        std::vector<MeshPointId> _faceVertexPoints{};
        std::vector<MeshPolygon> _polygons{};
        std::vector<MeshEdge> _edges{};
        std::vector<MeshFaceVertexId> _faceVertexRefsByEdge{};
        std::vector<MeshPolygonGroup> _polygonGroups{};
        std::vector<MeshPointConnectivity> _pointConnectivity{};
        std::vector<MeshFaceVertexId> _faceVertexRefsByPoint{};
        MeshPointAttributes _pointAttributes{};
        MeshFaceVertexAttributes _faceVertexAttributes{};
        bool _connectivityDirty{};
    };
}
