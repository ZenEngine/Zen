#pragma once
#include <ZnCore/Misc/EnumBitFlags.h>
#include <cstdint>
#include <atomic>

namespace zen
{
	class IDevice;

	// sRGBなどをTextureFormatに追加するかどうかは、サンプラーの方でsRGB対応のものを用意するなどして、サンプル側で対応することもできると思います。
	enum class TextureFormat : uint8_t
	{
		Undefined = 0,
		R8_Unorm,
		R8_Uint,
		R8_Sint,
		R16_Uint,
		R16_Sint,
		R16_Float,
		R8G8_Unorm,
		R8G8_Uint,
		R32_Uint,
		R32_Sint,
		R32_Float,
		R16G16_Uint,
		R16G16_Sint, // UEはG16R16
		R16G16_Float,
		R8G8B8A8_Unorm,
		R8G8B8A8_Uint,
		R8G8B8A8_Snorm,
		B8G8R8A8_Unorm,
		R9G9B9E5_Ufloat,
		// @TODO: A2R10G10B10系がWebGpuでないのを調査。
		R32G32_Uint,

		// @TODO: WebGpuでRgb32系がないのを調査。
		// @TODO: ShadowDepth etc...
		Bc1Rgba_Unorm, // DXT1
		Bc2Rgba_Unorm, // DXT3
		Bc3Rgba_Unorm, // DXT5
		Bc4R_Unorm,
		Bc5Rg_Unorm, // Bc5のSnorm版はバリエーションを減らすために現状はサポートしていない。
		Bc6HRgb_Float,
		Bc7Rgba_Unorm,

		Count
	};

	enum class RhiValidationLevel : uint8_t
	{ 
		Full,
		Disabled 
	};

	enum class AccessType : uint32_t
	{
		Undefined = 0,
		RenderTarget,
		Present, 
	};

	struct DeviceDesc final
	{
	};

	struct BufferDesc final
	{
	};


	enum class TextureUsage : uint8_t
	{
		None = 0,
		ShaderResource = 0x01,
		RenderTarget = 0x02,
		UnorderedAccess = 0x04,
		CopySource = 0x08,
		CopyDestination = 0x10,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(TextureUsage)


	enum class TextureDimension : uint8_t
	{
		Texture1D = 0,
		Texture2D,
		Texture3D
	};

	struct TextureDesc final
	{
		uint32_t width{};
		uint32_t height{};
		uint16_t depthOrArraySize{ 1 };
		TextureFormat format{};
		/// テクスチャのミップマップの総数。1の場合はミップマップなし。
		uint8_t numMipLevels{ 1 };
		/// テクスチャのサンプル数。1の場合はマルチサンプリングなし。
		uint8_t numSamples{ 1 };

		TextureDimension dimension{ TextureDimension::Texture2D };
		TextureUsage usage{ TextureUsage::None };
		bool srgb{ false };

		static TextureDesc Create2D(uint32_t inWidth, uint32_t inHeight, TextureFormat inFormat, uint8_t inNumMipLevels = 1, bool srgb = false)
		{
			return TextureDesc
			{ 
				.width = inWidth, 
				.height = inHeight,
				.depthOrArraySize = 1,
				.format = inFormat,
				.numMipLevels = inNumMipLevels,
				.numSamples = 1,
				.dimension = TextureDimension::Texture2D,
				.usage = TextureUsage::ShaderResource,
				.srgb = srgb
			};
		}

	};

	enum class TextureViewDimension : uint8_t
	{
		Texture1D,
		Texture2D,
		Texture2DArray,
		TextureCube,
		TextureCubeArray,
		Texture3D
	};

	struct TextureViewDesc final
	{
		TextureFormat format{};
		TextureViewDimension dimension{};
		/** テクスチャビューからアクセスできる最初の（最も詳細な）ミップマップレベル。*/
		uint8_t mostDetailedMip{ 0 };
	};

	struct SwapChainDesc final
	{
		uint32_t width{};
		uint32_t height{};
		uint32_t numBackBuffers{ 3 };
		TextureFormat format{};
		void* windowHandle{ nullptr };
	};

	class IRefCounted
	{
	public:
		virtual ~IRefCounted() = default;
		virtual void AddRef() = 0;
		virtual void Release() = 0;
	};

	class IDeviceChild : public IRefCounted
	{
	public:
		virtual ~IDeviceChild() = default;
		virtual IDevice* GetDevice() const = 0;
	};

	class DeviceResource
	{
	public:
		virtual ~DeviceResource() = default;

		DeviceResource(const DeviceResource&) = delete;
		DeviceResource& operator=(const DeviceResource&) = delete;

		void AddRef() const noexcept
		{
			_refCount.fetch_add(1, std::memory_order::relaxed);
		}

		void Release() const
		{
			if (_refCount.fetch_sub(1, std::memory_order::release) == 1)
			{
				std::atomic_thread_fence(std::memory_order::acquire);
				delete this;
			}
		}

	protected:
		DeviceResource() = default;

	private:
		mutable std::atomic<int32_t> _refCount{ 1 };
	};

	class Texture : public DeviceResource, public IDeviceChild
	{
	public:
		virtual ~Texture() = default;
		
	protected:
		Texture() = default;
	};

	class ISwapChain
	{
	public:

	};
	
	class ICommandList
	{
	public:
		virtual ~ICommandList() = default;
		virtual void BeginRenderPass() = 0;
		virtual void EndRenderPass() = 0;
		virtual void Close() = 0;
	};

	class ICommandQueue
	{
	public:
		virtual ~ICommandQueue() = default;
	};

	class IDevice
	{
	public:
		virtual ~IDevice() = default;
	};

	struct InstanceDesc final
	{
	};

	class IInstance
	{
	public:
		virtual ~IInstance() = default;
	};

	IInstance* CreateInstance(const InstanceDesc& desc);
}