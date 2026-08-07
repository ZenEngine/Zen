#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <memory>

namespace zen
{
	struct AnimClipData; // ZnMeshCook/SkinnedMesh.h(cooked CPU payload)

	/**
	* runtime のアニメクリップ資産(Resource 層)。固定レートベイク済みトラック(frame-major)+
	* ルートモーション別トラックを CPU 保持するのみ。サンプリング/合成は Animation 層
	* (WorldAnimationAttachment)が行う。joint との結合は pathHash(バインド時に remap)。
	*/
	class ResAnimClip final : public Resource
	{
	public:
		/** wire 型 ID('ANIM')。C# `[AssetType(0x4D494E41u)]` と一致。 */
		static constexpr uint32_t kTypeId{ kAnimClipAssetTypeId };

		ZNENGINE_API ResAnimClip();
		ZNENGINE_API ~ResAnimClip() override;
		ZNENGINE_API ResAnimClip(ResAnimClip&&) noexcept;
		ZNENGINE_API ResAnimClip& operator=(ResAnimClip&&) noexcept;
		ResAnimClip(const ResAnimClip&) = delete;
		ResAnimClip& operator=(const ResAnimClip&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/**
		* 手続き生成(cooked ファイルを介さない)。dev content/テスト用 —
		* ResTexture::FromPixels と同じ流儀(AddProcedural で行を Ready にして使う)。
		*/
		ZNENGINE_API [[nodiscard]] static ResAnimClip FromClipData(AnimClipData clip);

		/** 復号済みクリップ(未ロード/失敗は null)。 */
		[[nodiscard]] const AnimClipData* Clip() const noexcept { return _clip.get(); }

	private:
		std::unique_ptr<AnimClipData> _clip{};
	};
}
