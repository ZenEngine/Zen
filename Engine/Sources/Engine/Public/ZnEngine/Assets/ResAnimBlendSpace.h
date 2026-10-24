#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/AnimBlendSpaceProduct.h>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	/**
	* ブレンドスペース資産(Resource 層・**純 CPU データ**。Docs/Design/AnimBlendSpace.md)。cooked product の blob を
	* そのまま保持し、サンプルは blob 内の view(コピーしない)。クリップは Guid で持つだけで、解決は再生側の Gather が行う
	* (資産どうしを実体参照で結ばない = クリップの再ロードでこの資産が壊れない)。
	*/
	class ResAnimBlendSpace final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.AnimBlendSpace");

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/**
		* product blob から立ち上げる(LoadProduct の本体。テストの合成 blob もここを通す)。
		* 検証: version / 参照範囲 / 次元(1 のみ)/ サンプル 1 つ以上・position 昇順で同位置なし・有限値 / rate 正 /
		* 追従の時定数 非負 / 倍率の上下限 0 < min <= max。
		*/
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }
		[[nodiscard]] Span<const AnimBlendSpaceSample> Samples() const noexcept { return _samples; }
		[[nodiscard]] float ParameterSmoothing() const noexcept { return _root != nullptr ? _root->parameterSmoothing : 0.0f; }
		[[nodiscard]] bool ScaleRateToMatchSpeed() const noexcept
		{
			return _root != nullptr && (_root->flags & AnimBlendSpaceFlags::kScaleRateToMatchSpeed) != 0;
		}
		[[nodiscard]] float RateScaleMin() const noexcept { return _root != nullptr ? _root->rateScaleMin : 1.0f; }
		[[nodiscard]] float RateScaleMax() const noexcept { return _root != nullptr ? _root->rateScaleMax : 1.0f; }

	private:
		const AnimBlendSpaceProduct* _root{ nullptr };
		Span<const AnimBlendSpaceSample> _samples{};
	};
}
