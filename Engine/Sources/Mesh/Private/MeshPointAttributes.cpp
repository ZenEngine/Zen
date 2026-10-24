#include <ZnMesh/MeshElements.h>
#include <cstddef>

namespace zen
{
    void MeshPointAttributes::Clear()
    {
        sourceIndices.Clear();
        skinWeights.Clear();
    }

    void MeshPointAttributes::Reserve(size_t pointCapacity)
    {
        sourceIndices.Reserve(pointCapacity);
        skinWeights.Reserve(pointCapacity);
    }

    void MeshPointAttributes::Resize(size_t pointCount)
    {
        sourceIndices.Resize(pointCount);
        skinWeights.Resize(pointCount);
    }

    void MeshPointAttributes::PushPoint()
    {
        sourceIndices.PushDefault();
        skinWeights.PushDefault();
    }
}
