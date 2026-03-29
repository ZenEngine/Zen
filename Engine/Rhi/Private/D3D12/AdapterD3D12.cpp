#include "AdapterD3D12.h"
#include "InstanceD3D12.h"

namespace zen
{
AdapterD3D12::AdapterD3D12(InstanceD3D12& instance)
: _instance{ instance }
, _dxgiAdapter{ instance.GetAdapter() }
{
}
}
