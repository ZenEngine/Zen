#include <ZnMesh/MeshTypes.h>
#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>
#include <cstdint>
#include <cstddef>

namespace zen
{
    namespace
    {
        [[nodiscard]] bool PointAttributeIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }
    }

    void MeshDescriptor::SetPointSourceIndex(MeshPointId point, uint32_t sourceIndex)
    {
        ZEN_EXPECTS(PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()));
        _pointAttributes.sourceIndices.Set(point.GetValue(), sourceIndex);
    }

    bool MeshDescriptor::HasPointSourceIndex(MeshPointId point) const noexcept
    {
        return PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()) && _pointAttributes.sourceIndices.Has(point.GetValue());
    }

    uint32_t MeshDescriptor::GetPointSourceIndex(MeshPointId point) const noexcept
    {
        ZEN_EXPECTS(PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()));
        return _pointAttributes.sourceIndices.Get(point.GetValue());
    }

    void MeshDescriptor::SetPointSkinWeights(MeshPointId point, const MeshPointSkinWeights& weights)
    {
        ZEN_EXPECTS(PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()));
        ZEN_EXPECTS(weights.influenceCount <= kMaxMeshSkinInfluences);
        _pointAttributes.skinWeights.Set(point.GetValue(), weights);
    }

    bool MeshDescriptor::HasPointSkinWeights(MeshPointId point) const noexcept
    {
        return PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()) && _pointAttributes.skinWeights.Has(point.GetValue());
    }

    const MeshPointSkinWeights& MeshDescriptor::GetPointSkinWeights(MeshPointId point) const noexcept
    {
        ZEN_EXPECTS(PointAttributeIsValidIndex(point.GetValue(), _pointPositions.size()));
        return _pointAttributes.skinWeights.Get(point.GetValue());
    }
}
