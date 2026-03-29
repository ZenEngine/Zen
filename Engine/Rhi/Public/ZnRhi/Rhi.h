#pragma once
#include <cstdint>

namespace zen
{
	class IDevice;

	enum class TextureFormat
	{
		R8Unorm,
		RGBA8Unorm,
		BGRA8Unorm,
	};

	enum class ResourceState : uint8_t
	{
		Present,
		RenderTarget,
		DepthWrite,
		ShaderResource,
		UnorderedAccess,
		CopySource,
		CopyDestination,
	};

	enum class RhiValidationLevel
	{ 
		Full,
		Disabled 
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

		static TextureDesc CreateTexture2D(uint32_t inWidth, uint32_t inHeight, TextureFormat inFormat, uint8_t inNumMipLevels)
		{
			// @TODO: FormatやSampleCountなども必要。
			return TextureDesc
			{ 
				.width = inWidth, 
				.height = inHeight,
				.depthOrArraySize = 1,
				.format = inFormat,
				.numMipLevels = inNumMipLevels,
				.numSamples = 1,
				.dimension = TextureDimension::Texture2D,
				.usage = TextureUsage::ShaderResource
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

	class ITexture : public IDeviceChild
	{
	public:
		virtual ~ITexture() = default;
	};

	class ISwapChain
	{
	public:
		virtual ~ISwapChain() = default;
		virtual void Present(uint32_t syncInterval) = 0;
		virtual ITexture* GetCurrentBackBuffer() const = 0;
	};
	
	class ICommandList
	{
	public:
		virtual ~ICommandList() = default;
		/// コマンドの記録を開始します。
		virtual void Open() = 0;
		virtual void BeginRenderPass() = 0;
		virtual void EndRenderPass() = 0;
		/// リソースの状態を遷移させます。
		virtual void TransitionBarrier(ITexture* texture, ResourceState before, ResourceState after) = 0;
		/// レンダーターゲットをクリアします。
		virtual void ClearRenderTarget(ITexture* texture, float r, float g, float b, float a) = 0;
		/// コマンドの記録を終了します。
		virtual void Close() = 0;
	};

	class ICommandQueue
	{
	public:
		virtual ~ICommandQueue() = default;
		/// コマンドリストを実行します。
		virtual void Execute(ICommandList* commandList) = 0;
		/// GPU の処理が完了するまで待ちます。
		virtual void WaitForIdle() = 0;
	};

	class IDevice
	{
	public:
		virtual ~IDevice() = default;
		virtual ICommandList* CreateCommandList() = 0;
		virtual ISwapChain* CreateSwapChain(const SwapChainDesc& desc) = 0;
		virtual ICommandQueue* GetGraphicsQueue() = 0;
	};

	struct InstanceDesc final
	{
	};

	class IInstance
	{
	public:
		virtual ~IInstance() = default;
		virtual IDevice* CreateDevice() = 0;
	};

	IInstance* CreateInstance(const InstanceDesc& desc);
}