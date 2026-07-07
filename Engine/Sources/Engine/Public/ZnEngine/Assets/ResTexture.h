#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	/**
	* テクスチャ資産(Resource 層)。identity(基底 Guid)+ per-asset の `TextureRenderResource`(GPU)を束ねる。
	* マテリアルは `SrvIndex()` を bindless index として GpuMaterial レコードに載せる。GPU 解放は
	* `Destroy(device)`(基底 override・device 破棄前)。
	*
	* 汎用 Load 経路に対応: `Serialize` が cooked `.znasset`(texcook 出力の `CookedTextureData`=独自形式)を
	* CPU ピクセルへ復号(device 非依存)、`PostLoad` が GPU テクスチャを生成する。手続き生成は `FromPixels`
	* (device で即 GPU 化)。`kTypeId` は C# `Texture2DAsset [AssetType(0x32584554u)]`='TEX2' と一致。
	*/
	class ResTexture final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C++ `kTexture2DAssetTypeId`/C# `[AssetType]` と一致('TEX2')。 */
		static constexpr uint32_t kTypeId{ 0x32584554u };

		ResTexture() = default;
		ResTexture(ResTexture&&) noexcept = default;
		ResTexture& operator=(ResTexture&&) noexcept = default;
		ResTexture(const ResTexture&) = delete;
		ResTexture& operator=(const ResTexture&) = delete;

		/** in-memory ピクセル(RGBA8)から生成する(手続き・device で即 GPU 化)。 */
		[[nodiscard]] ZNENGINE_API static ResTexture FromPixels(
			rhi::Device& device, GpuUploadManager& uploads, uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, const Guid& sourceGuid);

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset`(`CookedTextureData`)を CPU ピクセルへ復号する(device 非依存)。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** 復号済み CPU ピクセルから GPU テクスチャ(`TextureRenderResource`)を生成し、CPU 側は解放する。 */
		ZNENGINE_API void PostLoad(const ResourceInitContext& ctx) override;

		ZNENGINE_API void Destroy(rhi::Device& device) override;

		[[nodiscard]] uint32_t SrvIndex() const { return _renderResource.SrvIndex(); }
		[[nodiscard]] const TextureRenderResource& RenderResource() const { return _renderResource; }

	private:
		TextureRenderResource _renderResource{};
		// Serialize→PostLoad 間だけ保持する CPU 側の復号結果(PostLoad で GPU 化後にクリア)。
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		rhi::TextureFormat _format{ rhi::TextureFormat::R8G8B8A8_Unorm };
		bool _srgb{ false }; // cooked の srgb フラグ(アルベド=true)。SRV を sRGB として読む。
		std::vector<std::byte> _pixels{};
	};
}
