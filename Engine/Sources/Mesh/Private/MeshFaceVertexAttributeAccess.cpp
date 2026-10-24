#include <ZnMesh/MeshTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Color.h>
#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>
#include <cstdint>
#include <cstddef>

namespace zen
{
    namespace
    {
        [[nodiscard]] bool FaceVertexAttributeIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }
    }

    void MeshDescriptor::SetFaceVertexNormal(MeshFaceVertexId faceVertex, const Vector3f& normal)
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        _faceVertexAttributes.normals.Set(faceVertex.GetValue(), normal);
    }

    void MeshDescriptor::SetFaceVertexTangent(MeshFaceVertexId faceVertex, const Vector3f& tangent)
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        _faceVertexAttributes.tangents.Set(faceVertex.GetValue(), tangent);
    }

    void MeshDescriptor::SetFaceVertexBitangent(MeshFaceVertexId faceVertex, const Vector3f& bitangent)
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        _faceVertexAttributes.bitangents.Set(faceVertex.GetValue(), bitangent);
    }

    void MeshDescriptor::SetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel, const MeshTexCoord2f& texCoord)
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        ZEN_EXPECTS(channel < kMaxMeshTexCoordChannels);
        _faceVertexAttributes.texCoords[channel].Set(faceVertex.GetValue(), texCoord);
    }

    void MeshDescriptor::SetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel, const LinearColor& color)
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        ZEN_EXPECTS(channel < kMaxMeshColorChannels);
        _faceVertexAttributes.colors[channel].Set(faceVertex.GetValue(), color);
    }

    void MeshDescriptor::SetPolygonFaceVertexNormal(MeshPolygonId polygon, uint32_t localFaceVertexIndex, const Vector3f& normal)
    {
        SetFaceVertexNormal(GetPolygonFaceVertexId(polygon, localFaceVertexIndex), normal);
    }

    void MeshDescriptor::SetPolygonFaceVertexTexCoord(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const MeshTexCoord2f& texCoord)
    {
        SetFaceVertexTexCoord(GetPolygonFaceVertexId(polygon, localFaceVertexIndex), channel, texCoord);
    }

    void MeshDescriptor::SetPolygonFaceVertexColor(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const LinearColor& color)
    {
        SetFaceVertexColor(GetPolygonFaceVertexId(polygon, localFaceVertexIndex), channel, color);
    }

    bool MeshDescriptor::HasFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept
    {
        return FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()) && _faceVertexAttributes.normals.Has(faceVertex.GetValue());
    }

    bool MeshDescriptor::HasFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept
    {
        return FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()) && channel < kMaxMeshTexCoordChannels && _faceVertexAttributes.texCoords[channel].Has(faceVertex.GetValue());
    }

    bool MeshDescriptor::HasFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept
    {
        return FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()) && channel < kMaxMeshColorChannels && _faceVertexAttributes.colors[channel].Has(faceVertex.GetValue());
    }

    const Vector3f& MeshDescriptor::GetFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        return _faceVertexAttributes.normals.Get(faceVertex.GetValue());
    }

    const MeshTexCoord2f& MeshDescriptor::GetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        ZEN_EXPECTS(channel < kMaxMeshTexCoordChannels);
        return _faceVertexAttributes.texCoords[channel].Get(faceVertex.GetValue());
    }

    const LinearColor& MeshDescriptor::GetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept
    {
        ZEN_EXPECTS(FaceVertexAttributeIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        ZEN_EXPECTS(channel < kMaxMeshColorChannels);
        return _faceVertexAttributes.colors[channel].Get(faceVertex.GetValue());
    }
}
