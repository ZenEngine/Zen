#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	* テクスチャの per-asset render resource(GPU テクスチャ + bindless SRV index)。`TextureAsset` が所有。
	* これ自体は識別子を持たず直列化もされない(直列化形は cooked ピクセル/.znasset)。move-only。
	* 現状 RGBA8(R8G8B8A8_Unorm)のみ・mip 無し(骨格)。
	*/
	class ZNRENDERER_API TextureRenderResource final
	{
	public:
		TextureRenderResource() = default;
		TextureRenderResource(TextureRenderResource&&) noexcept = default;
		TextureRenderResource& operator=(TextureRenderResource&&) noexcept = default;
		TextureRenderResource(const TextureRenderResource&) = delete;
		TextureRenderResource& operator=(const TextureRenderResource&) = delete;

		/** GPU テクスチャを生成しピクセル(RGBA8, 行密)をアップロードする(同期・ステージング経由)。 */
		static TextureRenderResource Create(
			rhi::Device& device, uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, const char8_t* debugName = u8"Texture");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _texture.IsValid(); }
		[[nodiscard]] uint32_t SrvIndex() const { return _srvIndex; } // bindless(シェーダが引く)
		[[nodiscard]] rhi::TextureHandle Texture() const { return _texture; }

	private:
		rhi::TextureHandle _texture{};
		uint32_t _srvIndex{ rhi::InvalidBindlessIndex };
	};
}
