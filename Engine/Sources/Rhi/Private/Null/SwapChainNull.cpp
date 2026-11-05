#include <ZnRhi/Null/SwapChainNull.h>

#include <ZnRhi/Null/DeviceNull.h>

namespace zen::rhi
{
	SwapChainNull::SwapChainNull(DeviceNull& device, const SwapChainDesc& desc)
		: _device{ device }
		, _desc{ desc }
		, _sdrFormat{ desc.format }
	{
	}

	ResultCode SwapChainNull::Init()
	{
		CreateBackBuffers();
		return ResultCode::Success;
	}

	void SwapChainNull::CreateBackBuffers()
	{
		_backBuffers.clear();
		const uint32_t count{ _desc.numBackBuffers > 0 ? _desc.numBackBuffers : 1 };
		for (uint32_t i{ 0 }; i < count; ++i)
		{
			TextureDesc desc{};
			desc.width = _desc.width > 0 ? _desc.width : 1;
			desc.height = _desc.height > 0 ? _desc.height : 1;
			desc.format = _desc.format;
			desc.usage = TextureUsage::RenderTarget;
			desc.dimension = TextureDimension::Texture2D;
			_backBuffers.push_back(_device.RegisterBackBuffer(desc));
		}
		_currentBackBufferIndex = 0;
	}

	bool SwapChainNull::Resize(uint32_t width, uint32_t height)
	{
		for (const TextureHandle handle : _backBuffers)
		{
			_device.DestroyTexture(handle);
		}
		_desc.width = width;
		_desc.height = height;
		CreateBackBuffers();
		return true;
	}

	bool SwapChainNull::SetColorSpace(const SwapChainColorSpace colorSpace)
	{
		if (colorSpace == _colorSpace)
		{
			return true;
		}
		_colorSpace = colorSpace;
		_desc.format = colorSpace == SwapChainColorSpace::ScRgb ? TextureFormat::R16G16B16A16_Float
			: colorSpace == SwapChainColorSpace::Hdr10 ? TextureFormat::R10G10B10A2_Unorm
			: _sdrFormat;
		return Resize(_desc.width, _desc.height);
	}

	bool SwapChainNull::SetSdrFormat(const TextureFormat format)
	{
		if (!IsSdrSwapChainFormat(format))
		{
			return false;
		}
		if (format == _sdrFormat)
		{
			return true;
		}
		_sdrFormat = format;
		if (_colorSpace != SwapChainColorSpace::Srgb)
		{
			return true;
		}
		_desc.format = format;
		return Resize(_desc.width, _desc.height);
	}
}
