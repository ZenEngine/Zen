#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <memory>

namespace zen
{
	struct SkeletonData; // ZnMeshCook/SkinnedMesh.h(cooked CPU payload)

	/**
	* runtime のスケルトン資産(Resource 層)。アニメ骨格の定義(joint 木+bind local TRS)のみを持つ。
	* inverse bind はここには無い(glTF の skin と同じ境界 — SkinnedMesh 側の SkinBinding が所有)。
	* ResStaticMesh と同形: CPU データ保持のみ・GPU/評価器はここでは作らない。
	*/
	class ResSkeleton final : public Resource
	{
	public:
		/** wire 型 ID('SKEL')。C# `[AssetType(0x4C454B53u)]` と一致。 */
		static constexpr uint32_t kTypeId{ kSkeletonAssetTypeId };

		ZNENGINE_API ResSkeleton();
		ZNENGINE_API ~ResSkeleton() override;
		ZNENGINE_API ResSkeleton(ResSkeleton&&) noexcept;
		ZNENGINE_API ResSkeleton& operator=(ResSkeleton&&) noexcept;
		ResSkeleton(const ResSkeleton&) = delete;
		ResSkeleton& operator=(const ResSkeleton&) = delete;

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/**
		* 手続き生成(cooked ファイルを介さない)。dev content/テスト用 —
		* ResTexture::FromPixels と同じ流儀。joints は親→子順ソート済みで渡すこと。
		*/
		ZNENGINE_API [[nodiscard]] static ResSkeleton FromSkeletonData(SkeletonData skeleton);

		/** 復号済み骨格(未ロード/失敗は null)。joints は親→子順ソート済みが不変量。 */
		[[nodiscard]] const SkeletonData* Skeleton() const noexcept { return _skeleton.get(); }

	private:
		std::unique_ptr<SkeletonData> _skeleton{};
	};
}
