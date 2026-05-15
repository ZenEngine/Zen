#include <ZnRhi/Rhi.h>
#include "D3D12/InstanceD3D12.h"

namespace zen::rhi
{
    std::vector<TRefCountPtr<Adapter>> Instance::EnumerateAdapters()
    {
        return ResourceCast(this)->EnumerateAdaptersImpl();
    }

    TRefCountPtr<Device> Instance::CreateDevice(Adapter* adapter)
    {
        return ResourceCast(this)->CreateDeviceImpl(adapter);
    }

    void RhiResource::DeferDestroy()
    {
    }
}
