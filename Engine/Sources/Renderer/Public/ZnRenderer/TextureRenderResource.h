#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h

	/**
	* 2D テクスチャ 1 mip の密パックバイト数(cooked の連結規約: BC は 4x4 ブロック行、4 未満も 1 ブロック)。
	* 0 = mip の分割に未対応の形式(呼び出し側は mip0 のみへ縮退する)。
	*/
	[[nodiscard]] ZNRENDERER_API size_t TextureMipByteSize(rhi::TextureFormat format, uint32_t width, uint32_t height) noexcept;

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

		/**
		* GPU テクスチャを生成しピクセル(行密。RGBA8 / BC 系ブロック行)のアップロードを uploads へ積む。
		* 実データは描画前のバッチ Flush で GPU へコピーされる(呼び側での完了待ちは不要)。
		*/
		static TextureRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, bool srgb = false, const char8_t* debugName = u8"Texture",
			uint32_t mipCount = 1, rhi::TextureUsage extraUsage = rhi::TextureUsage::None);

		/**
		* キューブテクスチャ(6-slice 2D array + TextureCube ビュー SRV)を生成する。
		* pixels は face-major(+X,-X,+Y,-Y,+Z,-Z 外側 × mip 内側 = TextureCubeProduct の bulk 形)の
		* 密パック。mip/slice ごとのアップロードを uploads へ積む。
		*/
		static TextureRenderResource CreateCube(
			rhi::Device& device, GpuUploadManager& uploads, uint32_t faceSize, uint32_t mipCount,
			rhi::TextureFormat format, Span<const std::byte> pixels, const char8_t* debugName = u8"TextureCube");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _texture.IsValid(); }
		[[nodiscard]] uint32_t SrvIndex() const { return _srvIndex; } // bindless(シェーダが引く)
		[[nodiscard]] rhi::TextureHandle Texture() const { return _texture; }

	private:
		rhi::TextureHandle _texture{};
		uint32_t _srvIndex{ rhi::InvalidBindlessIndex };
	};
}
