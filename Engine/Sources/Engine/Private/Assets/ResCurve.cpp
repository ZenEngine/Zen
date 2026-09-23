#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<CurveProduct>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogCurveAsset, Info, All);
	}

	bool ResCurveBase::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResCurveBase::LoadFromBlob(ProductStorage&& blob)
	{
		// payload = ZPRB(CurveProduct)。version 不一致・破損は Open/Resolve 失敗 = 再 cook 対象(fail-loud)。
		const std::optional<ProductView<CurveProduct>> view{ ProductView<CurveProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const CurveProduct& root{ view->Root() };
		Span<const CurveProductChannel> channels{};
		Span<const CurveProductKey> keys{};
		if (!ResolveInto(*view, root.channels, channels) || !ResolveInto(*view, root.keys, keys))
		{
			return false;
		}
		if (root.rateNumerator == 0 || root.rateDenominator == 0)
		{
			ZEN_LOG(LogCurveAsset, Error, u8"Curve: レートが 0 です(再 cook が必要)");
			return false;
		}
		if (channels.size() != ExpectedChannelCount())
		{
			ZEN_LOG(LogCurveAsset, Error, u8"Curve: チャンネル数 {Actual} が型の期待値 {Expected} と一致しません",
				static_cast<uint32_t>(channels.size()), ExpectedChannelCount());
			return false;
		}
		for (const CurveProductChannel& channel : channels)
		{
			if (static_cast<uint64_t>(channel.keyStart) + channel.keyCount > keys.size()
				|| channel.preExtrapolation >= curves::kExtrapolationCount
				|| channel.postExtrapolation >= curves::kExtrapolationCount)
			{
				return false;
			}
			for (uint32_t i = 0; i < channel.keyCount; ++i)
			{
				const CurveProductKey& key{ keys[channel.keyStart + i] };
				if (key.interp >= curves::kInterpolationCount
					|| (key.weightMode & ~curves::kWeightMask) != 0
					|| !std::isfinite(key.tanInWeight) || key.tanInWeight < 0.0f
					|| !std::isfinite(key.tanOutWeight) || key.tanOutWeight < 0.0f
					|| (i > 0 && key.tick <= keys[channel.keyStart + i - 1].tick))
				{
					return false; // 評価器の前提(tick 昇順・同時刻なし)を満たさない
				}
			}
		}

		AdoptProduct(std::move(blob)); // move しても buffer のアドレスは動かない = view/Span は有効なまま
		_root = &root;
		_channels = channels;
		_keys = keys;
		return true;
	}

	curves::Rate ResCurveBase::TimeRate() const noexcept
	{
		if (_root == nullptr)
		{
			return curves::Rate{};
		}
		return curves::Rate{ .numerator = _root->rateNumerator, .denominator = _root->rateDenominator };
	}

	float ResCurveBase::EvaluateChannel(uint32_t channel, float seconds) const noexcept
	{
		if (_root == nullptr || channel >= _channels.size())
		{
			return 0.0f;
		}
		const CurveProductChannel& c{ _channels[channel] };
		const curves::Rate rate{ TimeRate() };
		return curves::Evaluate(_keys.subspan(c.keyStart, c.keyCount),
			static_cast<curves::Extrapolation>(c.preExtrapolation),
			static_cast<curves::Extrapolation>(c.postExtrapolation),
			rate, rate.SecondsToTicks(static_cast<double>(seconds)));
	}

	bool ResCurveBase::GetTimeRange(float& outMinSeconds, float& outMaxSeconds) const noexcept
	{
		int64_t minTick{ std::numeric_limits<int64_t>::max() };
		int64_t maxTick{ std::numeric_limits<int64_t>::min() };
		for (const CurveProductChannel& c : _channels)
		{
			if (c.keyCount == 0)
			{
				continue;
			}
			minTick = std::min(minTick, _keys[c.keyStart].tick);
			maxTick = std::max(maxTick, _keys[c.keyStart + c.keyCount - 1].tick);
		}
		if (minTick > maxTick)
		{
			return false;
		}
		const curves::Rate rate{ TimeRate() };
		outMinSeconds = static_cast<float>(rate.TicksToSeconds(static_cast<double>(minTick)));
		outMaxSeconds = static_cast<float>(rate.TicksToSeconds(static_cast<double>(maxTick)));
		return true;
	}
}
