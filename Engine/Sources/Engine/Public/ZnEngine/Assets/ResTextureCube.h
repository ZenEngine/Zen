#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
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
	* `kTypeId` は C# `TextureCubeAsset [AssetType(0x43584554u)]`='TEXC' と一致。
	*/
	class ResTextureCube final : public Resource
	{
	public:
		static constexpr uint32_t kTypeId{ kTextureCubeAssetTypeId };

		ResTextureCube() = default;
		ResTextureCube(ResTextureCube&&) noexcept = default;
		ResTextureCube& operator=(ResTextureCube&&) noexcept = default;
		ResTextureCube(const ResTextureCube&) = delete;
		ResTextureCube& operator=(const ResTextureCube&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked `.znasset`(`TextureCubeProduct` blob)を CPU ピクセルへ直読みする(device 非依存)。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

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
