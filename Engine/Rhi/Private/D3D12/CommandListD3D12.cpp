#include "CommandListD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "DxgiUtils.h"
#include <ZnMinimalCore/AssertionMacros.h>

namespace zen
{
	bool CommandListD3D12::Init(DeviceD3D12& device)
	{
		ID3D12Device* d3d12Device = device.GetDevice();

		HRESULT hr = d3d12Device->CreateCommandAllocator(
			D3D12_COMMAND_LIST_TYPE_DIRECT,
			IID_PPV_ARGS(_commandAllocator.GetInitAddress()));
		if (FAILED(hr))
		{
			return false;
		}

		hr = d3d12Device->CreateCommandList(
			0,
			D3D12_COMMAND_LIST_TYPE_DIRECT,
			_commandAllocator.Get(),
			nullptr,
			IID_PPV_ARGS(_commandList.GetInitAddress()));
		if (FAILED(hr))
		{
			return false;
		}

		// コマンドリストはOpen状態で作成されるため、一旦クローズしておく。
		_commandList->Close();
		return true;
	}

	void CommandListD3D12::Open()
	{
		_commandAllocator->Reset();
		_commandList->Reset(_commandAllocator.Get(), nullptr);
	}

	void CommandListD3D12::BeginRenderPass()
	{
	}

	void CommandListD3D12::EndRenderPass()
	{
	}

	void CommandListD3D12::TransitionBarrier(ITexture* texture, ResourceState before, ResourceState after)
	{
		ZEN_EXPECTS(texture != nullptr);
		auto* texD3D12 = static_cast<TextureD3D12*>(texture);

		const D3D12_RESOURCE_BARRIER barrier
		{
			.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
			.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
			.Transition =
			{
				.pResource = texD3D12->GetResource(),
				.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
				.StateBefore = DxgiUtils::ToD3D12ResourceState(before),
				.StateAfter = DxgiUtils::ToD3D12ResourceState(after),
			},
		};

		_commandList->ResourceBarrier(1, &barrier);
		// CPU 側のステートをコマンド記録時点で更新する。
		// GPU がバリアを実行するのはコマンドリスト実行後だが、
		// CPU 側のステートはコマンドリストの記録順序に基づいて管理するため、ここで更新する。
		texD3D12->SetCurrentState(DxgiUtils::ToD3D12ResourceState(after));
	}

	void CommandListD3D12::ClearRenderTarget(ITexture* texture, float r, float g, float b, float a)
	{
		ZEN_EXPECTS(texture != nullptr);
		const auto* texD3D12 = static_cast<const TextureD3D12*>(texture);

		const float clearColor[4]{ r, g, b, a };
		_commandList->ClearRenderTargetView(texD3D12->GetRTVHandle(), clearColor, 0, nullptr);
	}

	void CommandListD3D12::Close()
	{
		_commandList->Close();
	}
}
