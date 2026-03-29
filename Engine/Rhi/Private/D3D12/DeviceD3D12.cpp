#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "AdapterD3D12.h"
#include "CommandListD3D12.h"
#include "SwapChainD3D12.h"
#include <dxgi1_6.h>
#include <ZnMinimalCore/AssertionMacros.h>

namespace zen
{
namespace
{
inline TextureDimension ToTextureDimension(D3D12_RESOURCE_DIMENSION resourceDimension)
{
ZEN_EXPECTS(resourceDimension != D3D12_RESOURCE_DIMENSION_BUFFER);
ZEN_EXPECTS(resourceDimension != D3D12_RESOURCE_DIMENSION_UNKNOWN);
switch (resourceDimension)
{
case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
return TextureDimension::Texture1D;
case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
return TextureDimension::Texture2D;
case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
return TextureDimension::Texture3D;
default:
return TextureDimension::Texture2D;
}
}
}

CommandQueueD3D12::CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType)
: _commandListType{ commandListType }
{
}

bool CommandQueueD3D12::Init(ID3D12Device* device)
{
const D3D12_COMMAND_QUEUE_DESC queueDesc
{
.Type = _commandListType,
.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
.NodeMask = 0,
};

const HRESULT hr = device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(_commandQueue.GetInitAddress()));
return SUCCEEDED(hr);
}

bool CommandQueueD3D12::InitIdleFence(DeviceD3D12& device)
{
return _idleFence.Init(device);
}

void CommandQueueD3D12::Execute(ICommandList* commandList)
{
ZEN_EXPECTS(commandList != nullptr);
auto* cmdListD3D12 = static_cast<CommandListD3D12*>(commandList);
ID3D12CommandList* d3d12Lists[]{ cmdListD3D12->GetNativeCommandList() };
_commandQueue->ExecuteCommandLists(1, d3d12Lists);
}

void CommandQueueD3D12::WaitForIdle()
{
_idleFence.Signal(*this);
_idleFence.WaitForGpu();
}

DeviceD3D12::DeviceD3D12(AdapterD3D12& adapter)
: _adapter{ adapter }
, _graphicsQueue{ D3D12_COMMAND_LIST_TYPE_DIRECT }
{
}

bool DeviceD3D12::Init()
{
// @TODO: FeatureLevelは12_1を指定しているが、より低いフィーチャーレベルもサポートする必要がある。
HRESULT hr = D3D12CreateDevice(_adapter.GetAdapter(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(_device.GetInitAddress()));
if (FAILED(hr))
{
return false;
}

if (!_graphicsQueue.Init(_device.Get()))
{
return false;
}

// アイドル待機用フェンスを初期化する。
if (!_graphicsQueue.InitIdleFence(*this))
{
return false;
}

return true;
}

ICommandList* DeviceD3D12::CreateCommandList()
{
auto* commandList = new CommandListD3D12();
if (!commandList->Init(*this))
{
delete commandList;
return nullptr;
}
return commandList;
}

ISwapChain* DeviceD3D12::CreateSwapChain(const SwapChainDesc& desc)
{
auto* swapChain = new SwapChainD3D12(_adapter);
if (!swapChain->Init(*this, desc))
{
delete swapChain;
return nullptr;
}
return swapChain;
}

ICommandQueue* DeviceD3D12::GetGraphicsQueue()
{
return &_graphicsQueue;
}
}
