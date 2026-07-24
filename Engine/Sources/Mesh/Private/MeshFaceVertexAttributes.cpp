#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnCore/Math/Color.h>
#include <ZnMesh/MeshElements.h>
#include <cstddef>

namespace zen
{
    void MeshFaceVertexAttributes::Clear()
    {
        normals.Clear();
        tangents.Clear();
        bitangents.Clear();
        for (MeshAttributeChannel<MeshTexCoord2f>& channel : texCoords)
            channel.Clear();
        for (MeshAttributeChannel<LinearColor>& channel : colors)
            channel.Clear();
    }

    void MeshFaceVertexAttributes::Reserve(size_t faceVertexCapacity)
    {
        normals.Reserve(faceVertexCapacity);
        tangents.Reserve(faceVertexCapacity);
        bitangents.Reserve(faceVertexCapacity);
        for (MeshAttributeChannel<MeshTexCoord2f>& channel : texCoords)
            channel.Reserve(faceVertexCapacity);
        for (MeshAttributeChannel<LinearColor>& channel : colors)
            channel.Reserve(faceVertexCapacity);
    }

    void MeshFaceVertexAttributes::Resize(size_t faceVertexCount)
    {
        normals.Resize(faceVertexCount);
        tangents.Resize(faceVertexCount);
        bitangents.Resize(faceVertexCount);
        for (MeshAttributeChannel<MeshTexCoord2f>& channel : texCoords)
            channel.Resize(faceVertexCount);
        for (MeshAttributeChannel<LinearColor>& channel : colors)
            channel.Resize(faceVertexCount);
    }

    void MeshFaceVertexAttributes::PushFaceVertex()
    {
        normals.PushDefault();
        tangents.PushDefault();
        bitangents.PushDefault();
        for (MeshAttributeChannel<MeshTexCoord2f>& channel : texCoords)
            channel.PushDefault();
        for (MeshAttributeChannel<LinearColor>& channel : colors)
            channel.PushDefault();
    }
}
