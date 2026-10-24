#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<AnimBlendSpaceProduct>
#include <ZnCore/Logging/Log.h>

#include <cmath>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogAnimBlendSpace, Info, All);
	}

	bool ResAnimBlendSpace::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResAnimBlendSpace::LoadFromBlob(ProductStorage&& blob)
	{
		// payload = ZPRB(AnimBlendSpaceProduct)。version 不一致・破損は Open/Resolve 失敗 = 再 cook 対象(fail-loud)。
		const std::optional<ProductView<AnimBlendSpaceProduct>> view{ ProductView<AnimBlendSpaceProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const AnimBlendSpaceProduct& root{ view->Root() };
		Span<const AnimBlendSpaceSample> samples{};
		if (!ResolveInto(*view, root.samples, samples))
		{
			return false;
		}
		if (root.dimensions != 1)
		{
			ZEN_LOG(LogAnimBlendSpace, Error, u8"AnimBlendSpace: 次元 {Dimensions} は未対応です(1 のみ)", static_cast<uint32_t>(root.dimensions));
			return false;
		}
		if (samples.empty())
		{
			ZEN_LOG(LogAnimBlendSpace, Error, u8"AnimBlendSpace: サンプルがありません");
			return false;
		}
		if (!std::isfinite(root.parameterSmoothing) || root.parameterSmoothing < 0.0f
			|| !std::isfinite(root.rateScaleMin) || !std::isfinite(root.rateScaleMax)
			|| root.rateScaleMin <= 0.0f || root.rateScaleMin > root.rateScaleMax)
		{
			return false;
		}
		for (size_t i = 0; i < samples.size(); ++i)
		{
			const AnimBlendSpaceSample& sample{ samples[i] };
			if (!std::isfinite(sample.position) || !std::isfinite(sample.rate) || sample.rate <= 0.0f
				|| (i > 0 && sample.position <= samples[i - 1].position))
			{
				return false; // 評価器の前提(position 昇順・同位置なし・rate 正)を満たさない
			}
		}

		AdoptProduct(std::move(blob)); // move しても buffer のアドレスは動かない = view/Span は有効なまま
		_root = &root;
		_samples = samples;
		return true;
	}
}
