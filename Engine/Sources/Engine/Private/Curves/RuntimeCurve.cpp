#include <ZnEngine/Curves/RuntimeCurve.h>
#include <ZnEngine/Assets/ResourceManager.h>

namespace zen
{
	namespace
	{
		[[nodiscard]] curves::Extrapolation ToExtrapolation(uint8_t mode) noexcept
		{
			return mode < curves::kExtrapolationCount ? static_cast<curves::Extrapolation>(mode) : curves::Extrapolation::Constant;
		}

		/** 解決済みの資産(ポインタを持ち、ロード済み)。 */
		template<class TCurve>
		[[nodiscard]] const TCurve* ResolvedAsset(const TResourcePtr<TCurve>& asset) noexcept
		{
			const TCurve* curve{ asset.Get() };
			return curve != nullptr && curve->IsLoaded() ? curve : nullptr;
		}

		/** guid を ResourceManager で引いた現世代(Ready のときだけ)。引けなければ解決済みポインタへ落ちる。 */
		template<class TCurve>
		[[nodiscard]] TResourcePtr<TCurve> LookupAsset(const TResourcePtr<TCurve>& asset, const ResourceManager& resources) noexcept
		{
			const Guid& id{ asset.GetResourceId() };
			if (!id.IsValid())
			{
				return {};
			}
			if (TResourcePtr<TCurve> current{ resources.TryGet<TCurve>(ResourceId{ id }) }; current && current->IsLoaded())
			{
				return current;
			}
			return ResolvedAsset(asset) != nullptr ? asset : TResourcePtr<TCurve>{};
		}

		[[nodiscard]] float EvaluateEmbedded(const RuntimeFloatCurve& c, float seconds) noexcept
		{
			const curves::Rate rate{ RuntimeCurveRate::Of(c.rateNumerator, c.rateDenominator) };
			return c.channel.Evaluate(rate, rate.SecondsToTicks(static_cast<double>(seconds)));
		}

		[[nodiscard]] Vector3f EvaluateEmbedded(const RuntimeVectorCurve& c, float seconds) noexcept
		{
			const curves::Rate rate{ RuntimeCurveRate::Of(c.rateNumerator, c.rateDenominator) };
			const double tick{ rate.SecondsToTicks(static_cast<double>(seconds)) };
			return Vector3f{ c.x.Evaluate(rate, tick), c.y.Evaluate(rate, tick), c.z.Evaluate(rate, tick) };
		}

		[[nodiscard]] LinearColor EvaluateEmbedded(const RuntimeLinearColorCurve& c, float seconds) noexcept
		{
			const curves::Rate rate{ RuntimeCurveRate::Of(c.rateNumerator, c.rateDenominator) };
			const double tick{ rate.SecondsToTicks(static_cast<double>(seconds)) };
			return LinearColor{ c.r.Evaluate(rate, tick), c.g.Evaluate(rate, tick), c.b.Evaluate(rate, tick), c.a.Evaluate(rate, tick) };
		}
	}

	float RuntimeCurveChannel::Evaluate(curves::Rate rate, double tick) const noexcept
	{
		return curves::Evaluate(Span<const RuntimeCurveKey>{ keys.GetData(), static_cast<size_t>(keys.Num()) },
			ToExtrapolation(preExtrapolation), ToExtrapolation(postExtrapolation), rate, tick);
	}

	float RuntimeFloatCurve::Evaluate(float seconds) const noexcept
	{
		const ResCurveFloat* curve{ ResolvedAsset(asset) };
		return curve != nullptr ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}

	float RuntimeFloatCurve::Evaluate(float seconds, const ResourceManager& resources) const noexcept
	{
		const TResourcePtr<ResCurveFloat> curve{ LookupAsset(asset, resources) };
		return curve ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}

	Vector3f RuntimeVectorCurve::Evaluate(float seconds) const noexcept
	{
		const ResCurveVector* curve{ ResolvedAsset(asset) };
		return curve != nullptr ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}

	Vector3f RuntimeVectorCurve::Evaluate(float seconds, const ResourceManager& resources) const noexcept
	{
		const TResourcePtr<ResCurveVector> curve{ LookupAsset(asset, resources) };
		return curve ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}

	LinearColor RuntimeLinearColorCurve::Evaluate(float seconds) const noexcept
	{
		const ResCurveLinearColor* curve{ ResolvedAsset(asset) };
		return curve != nullptr ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}

	LinearColor RuntimeLinearColorCurve::Evaluate(float seconds, const ResourceManager& resources) const noexcept
	{
		const TResourcePtr<ResCurveLinearColor> curve{ LookupAsset(asset, resources) };
		return curve ? curve->Evaluate(seconds) : EvaluateEmbedded(*this, seconds);
	}
}
