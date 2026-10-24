#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名(cooker と共有)
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* キューブテクスチャ資産(環境マップ。Resource 層。**純 CPU データ**)。identity + CPU ピクセル
	* のみ(ResTexture と同型)。GPU 実体は renderer 側 RenderTextureSystem が所有する。
	*
	* `Serialize` が cooked `.znasset`(texcook --cube 出力の `TextureCubeProduct`)を直読みする。
	* ピクセルは face-major(+X,-X,+Y,-Y,+Z,-Z 外側 × mip 内側 = D3D12 サブリソース順)。
	* 正典型名は C# `TextureCubeAsset` の `[AssetType]` と一致させること(`ZN_ASSET_TYPE` 参照)。
	*/
	class ResTextureCube final : public Resource
	{
	public:
		ZN_ASSET_TYPE(AssetTypeNames::kTextureCube);

		ResTextureCube() = default;
		ResTextureCube(ResTextureCube&&) noexcept = default;
		ResTextureCube& operator=(ResTextureCube&&) noexcept = default;
		ResTextureCube(const ResTextureCube&) = delete;
		ResTextureCube& operator=(const ResTextureCube&) = delete;


		/** cooked `.znasset`(`TextureCubeProduct` blob)を CPU ピクセルへ直読みする(device 非依存)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		//--- residency(ResTexture と同じ契約)。
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		void EvictBulk() override
		{
			_pixels.clear();
			_pixels.shrink_to_fit();
			_bulkEvicted = true;
		}
		[[nodiscard]] bool HasBulkResident() const override { return !_bulkEvicted; }
		void AdoptBulk(Resource& fresh) override
		{
			if (fresh.TypeId() == kTypeId)
			{
				_pixels = std::move(static_cast<ResTextureCube&>(fresh)._pixels);
				_bulkEvicted = false;
			}
		}

		[[nodiscard]] uint32_t FaceSize() const noexcept { return _faceSize; }
		[[nodiscard]] uint32_t MipCount() const noexcept { return _mipCount; }
		[[nodiscard]] rhi::TextureFormat Format() const noexcept { return _format; }
		/** face-major 連結ピクセル(face 外側 × mip 内側)。 */
		[[nodiscard]] Span<const std::byte> Pixels() const noexcept
		{
			return Span<const std::byte>{ _pixels.data(), _pixels.size() };
		}

	private:
		uint32_t _faceSize{ 0 };
		uint32_t _mipCount{ 0 };
		rhi::TextureFormat _format{ rhi::TextureFormat::R16G16B16A16_Float };
		bool _bulkEvicted{ false };
		std::vector<std::byte> _pixels{};
	};
}
