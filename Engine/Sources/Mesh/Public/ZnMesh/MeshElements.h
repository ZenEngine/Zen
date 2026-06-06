#pragma once

#include <ZnMesh/MeshAttributeChannel.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace zen
{
    struct MeshPointAttributes final
    {
        void Clear();
        void Reserve(size_t pointCapacity);
        void Resize(size_t pointCount);
        void PushPoint();

        MeshAttributeChannel<uint32_t> sourceIndices{};
    };

    struct MeshFaceVertexAttributes final
    {
        void Clear();
        void Reserve(size_t faceVertexCapacity);
        void Resize(size_t faceVertexCount);
        void PushFaceVertex();

        MeshAttributeChannel<Vector3f> normals{};
        MeshAttributeChannel<Vector3f> tangents{};
        MeshAttributeChannel<Vector3f> bitangents{};
        std::array<MeshAttributeChannel<MeshTexCoord2f>, kMaxMeshTexCoordChannels> texCoords{};
        std::array<MeshAttributeChannel<LinearColor>, kMaxMeshColorChannels> colors{};
    };

    struct MeshPolygon final
    {
        MeshFaceVertexId firstFaceVertex{};
        uint32_t faceVertexCount{};
        MeshPolygonGroupId polygonGroup{};
        uint32_t smoothingGroup{};
    };

    struct MeshEdge final
    {
        MeshPointId point0{};
        MeshPointId point1{};
        uint32_t firstConnectedFaceVertex{};
        uint32_t connectedFaceVertexCount{};
    };

    struct MeshPointConnectivity final
    {
        uint32_t firstConnectedFaceVertex{};
        uint32_t connectedFaceVertexCount{};
    };

    struct MeshTriangle final
    {
        MeshFaceVertexId faceVertex0{};
        MeshFaceVertexId faceVertex1{};
        MeshFaceVertexId faceVertex2{};
    };

    struct MeshPolygonGroup final
    {
        std::string name{};
        uint32_t importedMaterialIndex{ kInvalidMeshElementIndex };
    };
}
