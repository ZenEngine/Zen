#pragma once
#include <ZnCore/Misc/EnumBitFlags.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <span>
#include <cstdint>
#include <atomic>
#include <memory>
#include <type_traits>
#include <vector>
#include <optional>

namespace zen::rhi
{
	class Device;

	inline constexpr uint32_t beginningOfGPUTime{ 1 };

	enum class CommandQueueType : uint8_t
	{
		Graphics = 0,
		Compute,
		Copy,

		Count
	};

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

	/**
	* AccessとStageを統合したEnum
	*/
	enum class MemoryAccess : uint32_t
	{
		Undefined = 0,
		VertexShading = 0x04,
		PixelShading = 0x08,
		RenderTarget = 0x10,
		ComputeShading = 0x20,
		Copy = 0x40,
	};

	enum class ValidationLevel : uint8_t
	{
		Full,
		Disabled
	};

	/** 
	* LoadOpとStoreOpをまとめたもの。 
	*/
	enum class RenderTargetAction : uint8_t
	{
		DontLoad_DontStore = 0, // 読み込みも書き込みも行わない。GPUが最適化できるようにするためのオプション。
		Clear_Store,
		Load_Store,

		Clear_DontStore,
		Load_DontStore,
		Clear_Resolve,
		Load_Resolve,
	};

	enum class DepthStencilTargetAction : uint8_t
	{
		DontLoad_DontStore = 0,
	};

	struct DeviceDesc final
	{
	};

	struct BufferDesc final
	{
	};

	enum class CullMode : uint8_t
	{
		None = 0,
		Front,
		Back
	};

	struct RasterDesc
	{
		CullMode cullMode{ CullMode::None };
	};


	enum class TextureUsage : uint8_t
	{
		None = 0,
		ShaderResource = 0x01, /// 読み取りテクスチャとして使用されることを示すフラグ。
		RenderTarget = 0x02, /// レンダーターゲットとして使用されることを示すフラグ。
		UnorderedAccess = 0x04, /// 読み書きテクスチャとして使用されることを示すフラグ。
		CopySource = 0x08,
		CopyDestination = 0x10,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(TextureUsage)

	// https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_dimension
	// https://docs.vulkan.org/refpages/latest/refpages/source/VkImageType.html
	enum class TextureDimension : uint8_t
	{
		Texture1D = 0,
		Texture2D,
		Texture3D
	};

	struct TextureDesc final
	{
		uint32_t width{ 1 };
		uint32_t height{ 1 };
		uint16_t depthOrArraySize{ 1 };
		TextureFormat format{ TextureFormat::Undefined };
		/// テクスチャのミップマップの総数。1の場合はミップマップなし。
		uint8_t numMipLevels{ 1 };
		/// テクスチャのサンプル数。1の場合はマルチサンプリングなし。
		uint8_t numSamples{ 1 };

		TextureDimension dimension{ TextureDimension::Texture2D };
		TextureUsage usage{ TextureUsage::None };
		bool srgb{ false };

		static TextureDesc Create2DDesc(uint32_t inWidth, uint32_t inHeight, TextureFormat inFormat, uint8_t inNumMipLevels = 1, bool inSrgb = false)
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
				.srgb = inSrgb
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

	//struct ViewDesc final
	//{
	//	uint8_t baseMip{ 0 };
	//	uint8_t numMipLevels{ 0 };
	//	uint16_t baseLayer{ 0 };
	//	uint16_t numLayers{ 0 };
	//};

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

	class RefCountObject : public virtual IRefCounted
	{
	public:
		void AddRef() override final
		{
			_refCount.fetch_add(1, std::memory_order::relaxed);
		}

		void Release() override final
		{
			if (_refCount.fetch_sub(1, std::memory_order::acq_rel) == 1)
			{
				OnFinalRelease();
			}
		}

	protected:
		RefCountObject() = default;
		virtual ~RefCountObject() = default;

		virtual void OnFinalRelease()
		{
			delete this;
		}

	private:
		std::atomic<uint32_t> _refCount{ 0 };
	};

	class IDeviceChild : public virtual IRefCounted
	{
	public:
		virtual ~IDeviceChild() = default;
		virtual Device& GetDevice() = 0;
	};

	class DeviceResource : public IDeviceChild, public RefCountObject
	{
	public:
		virtual ~DeviceResource() = default;

		DeviceResource(const DeviceResource&) = delete;
		DeviceResource& operator=(const DeviceResource&) = delete;

	protected:
		DeviceResource() = default;
		virtual void Destroy() { delete this; }
		void OnFinalRelease() override
		{
			Destroy();
		}
	};

	class Texture : public DeviceResource
	{
	public:
		virtual ~Texture() = default;
		
		const TextureDesc& GetDesc() const;

	protected:
		Texture() = default;
	};

	class SwapChain
	{
	public:
		virtual ~SwapChain() = default;
		virtual Texture* GetCurrentBackBuffer() const = 0;
	};


	inline constexpr uint32_t MaxSimultaneousRenderTargets = 8;
	struct RenderPassInfo final
	{
		struct ColorAttachment final
		{
			Texture* texture{ nullptr };
			int32_t arraySliceIndex{ -1 };
			uint8_t mipLevel{ 0 };
			RenderTargetAction action{ RenderTargetAction::DontLoad_DontStore };
			LinearColor clearColor{};
		};

		struct DepthAttachment final
		{
			Texture* texture{ nullptr };
			DepthStencilTargetAction action{ DepthStencilTargetAction::DontLoad_DontStore };
			float clearDepth{ 1.0f };
		};

		struct StencilAttachment final
		{
			Texture* texture{ nullptr };
			DepthStencilTargetAction action{ DepthStencilTargetAction::DontLoad_DontStore };
			uint8_t clearStencil{ 0 };
		};

		ColorAttachment colorRenderTargets[MaxSimultaneousRenderTargets];
		uint32_t numColorRenderTargets{ 0 };

		std::optional<DepthAttachment> depthTarget{};
		std::optional<StencilAttachment> stencilTarget{};
	};

	class Pipeline
	{
	public:
		virtual ~Pipeline() = default;
	};

	class CommandContext
	{
	public:
		virtual ~CommandContext() = default;

		void BeginRenderPass(const RenderPassInfo& renderPassInfo);
		void EndRenderPass();
		void PipelineBarrier(MemoryAccess before, MemoryAccess after);
	};

	struct SyncPoint final
	{
		uint64_t fenceValue{ 0 };
	};

	class CommandQueue
	{
	public:
		virtual ~CommandQueue() = default;
		SyncPoint SubmitBatch(std::span<CommandContext*> commandContexts);
		void WaitOnCpu(SyncPoint syncPoint);
	};

	class Device : public RefCountObject
	{
	public:
		virtual ~Device() = default;

		std::unique_ptr<SwapChain> CreateSwapChain(const SwapChainDesc& desc);
		CommandContext RentCommandContext(CommandQueueType queueType);
		bool CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline);

		CommandQueue& GetCommandQueue(CommandQueueType queueType);
	};

	class Adapter : public RefCountObject
	{
	public:
		virtual ~Adapter() = default;
	};


	class Instance
	{
	public:
		virtual ~Instance() = default;
		std::vector<TRefCountPtr<Adapter>> EnumerateAdapters();
		TRefCountPtr<Device> CreateDevice(Adapter* adapter);
	};

	Instance* CreateInstance(ValidationLevel validationLevel);

	template<typename T>
	struct ResourceTraits 
	{
		static_assert(sizeof(T) == 0, "ResourceTraits must be specialized");
	};

	template<typename RHIType, typename TReturnType = typename ResourceTraits<std::remove_const_t<RHIType>>::ConcreteType>
		requires (!std::is_const_v<RHIType>)
	static inline TReturnType* ResourceCast(RHIType* resource)
	{
		return static_cast<TReturnType*>(resource);
	}

	template<typename RHIType, typename TReturnType = typename ResourceTraits<RHIType>::ConcreteType>
	static inline const TReturnType* ResourceCast(const RHIType* resource)
	{
		return static_cast<const TReturnType*>(resource);
	}
}
