#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* テクスチャ資産(Resource 層)。identity(基底 Guid)+ **CPU ピクセル(復号済み)のみ**を持つ。
	* GPU 実体(テクスチャ+bindless SRV)はここでは作らない — Guid→GPU 実体の対応はブリッジ層
	* (RenderIntegration の TextureRenderCache)が持つ(Engine は Renderer を知らない)。
	*
	* `Serialize` が cooked `.znasset`(texcook 出力の `CookedTextureData`=独自形式)を CPU ピクセルへ
	* 復号し保持する。手続き生成は `FromPixels`(CPU のみ)。
	* `kTypeId` は C# `Texture2DAsset [AssetType(0x32584554u)]`='TEX2' と一致。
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

		/** in-memory ピクセルから生成する(手続き・CPU のみ。GPU 化はブリッジ層)。 */
		[[nodiscard]] ZNENGINE_API static ResTexture FromPixels(
			uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, const Guid& sourceGuid);

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset`(`CookedTextureData`)を CPU ピクセルへ復号する(device 非依存)。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		[[nodiscard]] uint32_t Width() const noexcept { return _width; }
		[[nodiscard]] uint32_t Height() const noexcept { return _height; }
		[[nodiscard]] rhi::TextureFormat Format() const noexcept { return _format; }
		[[nodiscard]] bool Srgb() const noexcept { return _srgb; }
		[[nodiscard]] Span<const std::byte> Pixels() const noexcept
		{
			return Span<const std::byte>{ _pixels.data(), _pixels.size() };
		}

	private:
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		rhi::TextureFormat _format{ rhi::TextureFormat::R8G8B8A8_Unorm };
		bool _srgb{ false }; // cooked の srgb フラグ(アルベド=true)。SRV を sRGB として読む。
		std::vector<std::byte> _pixels{}; // 復号済み CPU ピクセル(保持。GPU 化はブリッジ層)
	};
}
