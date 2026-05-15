#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnRhi/Rhi.h>
#include <vector>
#include <memory>

struct D3D12_RENDER_TARGET_VIEW_DESC;

struct ID3D12Resource;

namespace zen::rhi
{
	class DeviceD3D12;
	class RenderTargetViewD3D12;

	class TextureD3D12 final : public Texture
	{
	public:
		TextureD3D12(DeviceD3D12& device, const TextureDesc& desc);

		const TextureDesc& GetDesc() const { return _desc; }

		void ResizeRtv(std::size_t size);
		void EmplaceRtv(const D3D12_RENDER_TARGET_VIEW_DESC& rtvDesc, int32_t index);

		RenderTargetViewD3D12* GetRenderTargetView(uint8_t mipLevel, int32_t arraySliceIndex) const;


		void SetDebugName(const char* name);
		ResultCode InitAsSwapChainTexture(ID3D12Resource* swapChainTexture);
		void DeferDestroy() override;

	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12Resource> _resource{};
		TextureDesc _desc{};
		std::vector<std::shared_ptr<RenderTargetViewD3D12>> _renderTargetViews{};
	};

	template<>
	struct ResourceTraits<Texture>
	{
		using ConcreteType = TextureD3D12;
	};
}