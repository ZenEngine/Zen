#include <ZnEngine/Assets/ResSubsurfaceProfile.h>
#include <ZnEngine/Assets/Products/SubsurfaceProfileProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<SubsurfaceProfileProduct>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSubsurfaceProfile, Info, All);

		[[nodiscard]] bool IsFiniteNonNegative(const float value) noexcept
		{
			return std::isfinite(value) && value >= 0.0f;
		}
	}

	bool ResSubsurfaceProfile::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResSubsurfaceProfile::LoadFromBlob(ProductStorage&& blob)
	{
		// payload = ZPRB(SubsurfaceProfileProduct)。version 不一致・破損は Open 失敗 = 再 cook 対象。
		const std::optional<ProductView<SubsurfaceProfileProduct>> view{
			ProductView<SubsurfaceProfileProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const SubsurfaceProfileProduct& root{ view->Root() };

		// 値の検証(fail-loud)。NaN・負・未知の列挙値は描画側で除算や分岐を壊すので、ここで落として再 cook させる。
		const float values[]{
			root.diffusionDistanceR, root.diffusionDistanceG, root.diffusionDistanceB,
			root.transmission, root.thicknessScale, root.shadowThickness,
			root.roughness0, root.roughness1, root.lobeMix,
			root.boundaryBleedR, root.boundaryBleedG, root.boundaryBleedB,
			root.transmissionTintR, root.transmissionTintG, root.transmissionTintB,
			root.transmissionNormalScale };
		for (const float value : values)
		{
			if (!IsFiniteNonNegative(value))
			{
				ZEN_LOG(LogSubsurfaceProfile, Error, u8"SubsurfaceProfile: 値が有限の非負ではありません(再 cook が必要)");
				return false;
			}
		}
		if (root.albedoMode != kSubsurfaceAlbedoModePost && root.albedoMode != kSubsurfaceAlbedoModePrePost)
		{
			ZEN_LOG(LogSubsurfaceProfile, Error, u8"SubsurfaceProfile: 未知のアルベドの掛け方 {Mode}(再 cook が必要)",
				static_cast<uint32_t>(root.albedoMode));
			return false;
		}

		// 拡散距離は 0 で割る式に入るので下限を置く(0.01mm)。上限は置かない(蝋・翡翠は大きい)。
		constexpr float kMinDiffusionDistance{ 1e-5f };
		SubsurfaceProfileData data{};
		data.diffusionDistance[0] = (std::max)(root.diffusionDistanceR, kMinDiffusionDistance);
		data.diffusionDistance[1] = (std::max)(root.diffusionDistanceG, kMinDiffusionDistance);
		data.diffusionDistance[2] = (std::max)(root.diffusionDistanceB, kMinDiffusionDistance);
		data.transmission = root.transmission;
		data.thicknessScale = root.thicknessScale;
		data.shadowThickness = root.shadowThickness;
		data.roughness0 = std::clamp(root.roughness0, 0.05f, 4.0f);
		data.roughness1 = std::clamp(root.roughness1, 0.05f, 4.0f);
		data.lobeMix = std::clamp(root.lobeMix, 0.0f, 1.0f);
		data.boundaryBleed[0] = std::clamp(root.boundaryBleedR, 0.0f, 1.0f);
		data.boundaryBleed[1] = std::clamp(root.boundaryBleedG, 0.0f, 1.0f);
		data.boundaryBleed[2] = std::clamp(root.boundaryBleedB, 0.0f, 1.0f);
		data.transmissionTint[0] = root.transmissionTintR;
		data.transmissionTint[1] = root.transmissionTintG;
		data.transmissionTint[2] = root.transmissionTintB;
		data.transmissionNormalScale = std::clamp(root.transmissionNormalScale, 0.0f, 1.0f);
		data.albedoMode = root.albedoMode;

		_data = data;
		_loaded = true;
		++_generation;
		return true;
	}
}
