#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace zen
{
	/**
	* テクスチャ資産(Asset 層)。identity(Guid)+ per-asset の `TextureRenderResource`(GPU)を束ねる。
	* マテリアルは `SrvIndex()` を bindless index として GpuMaterial レコードに載せる。
	* move-only。GPU 解放は `Destroy(device)`(device 破棄前)。クラス非export・メソッドのみ ZNENGINE_API。
	* (骨格: 手続き生成 `FromPixels` のみ。.znasset Load・圧縮/mip は次段。)
	*/
	class TextureAsset final
	{
	public:
		TextureAsset() = default;
		TextureAsset(TextureAsset&&) noexcept = default;
		TextureAsset& operator=(TextureAsset&&) noexcept = default;
		TextureAsset(const TextureAsset&) = delete;
		TextureAsset& operator=(const TextureAsset&) = delete;

		/** in-memory ピクセル(RGBA8)から生成する(手続き/cook データ)。 */
		[[nodiscard]] ZNENGINE_API static TextureAsset FromPixels(
			rhi::Device& device, uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, const Guid& sourceGuid);

		/** cooked テクスチャ .znasset(texcook 出力)をロードする(BC7/RGBA8)。失敗で nullopt。 */
		[[nodiscard]] ZNENGINE_API static std::optional<TextureAsset> Load(rhi::Device& device, const char8_t* path);

		ZNENGINE_API void Destroy(rhi::Device& device);

		[[nodiscard]] uint32_t SrvIndex() const { return _renderResource.SrvIndex(); }
		[[nodiscard]] const TextureRenderResource& RenderResource() const { return _renderResource; }
		[[nodiscard]] const Guid& SourceGuid() const { return _guid; }

	private:
		Guid _guid{};
		TextureRenderResource _renderResource{};
	};
}
