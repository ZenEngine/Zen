#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <cstdint>

namespace zen
{
	/**
	* サブサーフェスのプロファイルの値(ランタイムが使う形。距離はメートル)。既定値 = 肌(r.SSS.* の既定と同じ)。
	* 描画側はこれを GPU の表の 1 要素へ写す(Docs/Design/SubsurfaceScattering.md §8.1)。
	*/
	struct SubsurfaceProfileData final
	{
		float diffusionDistance[3]{ 0.003f, 0.00105f, 0.0006f }; // Burley の d(m)。r / g / b
		float transmission{ 1.0f };
		float thicknessScale{ 0.02f };
		float shadowThickness{ 1.0f };
		float roughness0{ 0.75f };
		float roughness1{ 1.3f };
		float lobeMix{ 0.85f };
		float boundaryBleed[3]{ 0.0f, 0.0f, 0.0f };
		float transmissionTint[3]{ 1.0f, 1.0f, 1.0f };
		float transmissionNormalScale{ 0.3f };
		uint8_t albedoMode{ 0 }; // kSubsurfaceAlbedoMode*
	};

	/**
	* サブサーフェスのプロファイル(Docs/Design/SubsurfaceScattering.md §8.1)のランタイム資産。純 CPU データ。
	* マテリアル(Shading Model = SubsurfaceProfile)が参照し、描画側がシーンごとの表の枠へ登録する。
	*/
	class ResSubsurfaceProfile final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.SubsurfaceProfile");

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;
		/** product blob から立ち上げる(LoadProduct の本体。テストの合成 blob もここを通す)。 */
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return _loaded; }
		[[nodiscard]] const SubsurfaceProfileData& Data() const noexcept { return _data; }
		/** 値の世代(ロードで進む。描画側が前回写した世代と比べて、変わったときだけ表を書き直す)。 */
		[[nodiscard]] uint32_t Generation() const noexcept { return _generation; }

	private:
		SubsurfaceProfileData _data{};
		uint32_t _generation{ 1 };
		bool _loaded{ false };
	};
}
