#pragma once
#include <ZnRhi/Rhi.h>
#include <d3d12.h>
#include <dxgi.h>

namespace zen
{
	namespace DxgiUtils
	{
		inline DXGI_FORMAT ToSwapChainDxgiFormat(TextureFormat format)
		{
			switch (format)
			{
			case TextureFormat::RGBA8Unorm:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			case TextureFormat::BGRA8Unorm:
				return DXGI_FORMAT_B8G8R8A8_UNORM;
			default:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			}
		}

		inline DXGI_FORMAT ToRenderTargetDxgiFormat(TextureFormat format)
		{
			switch (format)
			{
			case TextureFormat::RGBA8Unorm:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			case TextureFormat::BGRA8Unorm:
				return DXGI_FORMAT_B8G8R8A8_UNORM;
			default:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			}
		}

		inline D3D12_RESOURCE_STATES ToD3D12ResourceState(ResourceState state)
		{
			switch (state)
			{
			case ResourceState::Present:
				return D3D12_RESOURCE_STATE_PRESENT;
			case ResourceState::RenderTarget:
				return D3D12_RESOURCE_STATE_RENDER_TARGET;
			case ResourceState::DepthWrite:
				return D3D12_RESOURCE_STATE_DEPTH_WRITE;
			case ResourceState::ShaderResource:
				return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			case ResourceState::UnorderedAccess:
				return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			case ResourceState::CopySource:
				return D3D12_RESOURCE_STATE_COPY_SOURCE;
			case ResourceState::CopyDestination:
				return D3D12_RESOURCE_STATE_COPY_DEST;
			default:
				return D3D12_RESOURCE_STATE_COMMON;
			}
		}
	}
}