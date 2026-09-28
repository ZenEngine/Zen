#include <ZnRenderer/VideoMemoryRenderScaleLimit.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderScaleLimit, Info, All);

	void VideoMemoryRenderScaleLimit::Reset() noexcept
	{
		*this = VideoMemoryRenderScaleLimit{};
	}

	float VideoMemoryRenderScaleLimit::Update(const rhi::VideoMemoryStatus& status, const uint64_t frameIndex, const Settings& settings)
	{
		if (!settings.enabled || !status.IsKnown())
		{
			if (_limit < 1.0f)
			{
				ZEN_LOG(LogRenderScaleLimit, Info, u8"内部解像度の自動制限を解除しました(無効化または予算不明)。");
			}
			Reset();
			return _limit;
		}

		const float minScale{ std::clamp(settings.minScale, 0.25f, 1.0f) };
		const uint64_t framesSinceChange{ _hasChanged ? frameIndex - _lastChangeFrame : ~0ull };
		constexpr uint64_t kMB{ 1024ull * 1024ull };

		if (status.IsOverBudget())
		{
			if (_limit > minScale && framesSinceChange >= LowerCooldownFrames)
			{
				// 戻した直後の超過 = 戻しすぎ。次に戻すまでの待ちを延ばす。
				if (_hasRaised && frameIndex - _lastRaiseFrame <= RaiseProbationFrames)
				{
					_raiseCooldownFrames = (std::min)(_raiseCooldownFrames * 2, MaxRaiseCooldownFrames);
				}
				_limit = (std::max)(minScale, _limit * StepFactor);
				_hasChanged = true;
				_lastChangeFrame = frameIndex;
				ZEN_LOG(LogRenderScaleLimit, Warning,
					u8"ビデオメモリ予算超過(使用 {Used} MB / 予算 {Budget} MB)のため内部解像度の上限を {Limit} へ下げました"
					u8"(r.RenderScale.VramLimit=0 で無効)。",
					status.usageBytes / kMB, status.budgetBytes / kMB, _limit);
			}
			return _limit;
		}

		if (_limit < 1.0f && framesSinceChange >= _raiseCooldownFrames)
		{
			const uint64_t headroom{ status.budgetBytes - status.usageBytes };
			if (static_cast<double>(headroom) >= static_cast<double>(status.budgetBytes) * RaiseHeadroomRatio)
			{
				_limit = _limit / StepFactor;
				if (_limit > 0.99f)
				{
					_limit = 1.0f;
				}
				_hasChanged = true;
				_lastChangeFrame = frameIndex;
				_hasRaised = true;
				_lastRaiseFrame = frameIndex;
				ZEN_LOG(LogRenderScaleLimit, Info,
					u8"ビデオメモリに空きができたため内部解像度の上限を {Limit} へ戻しました(使用 {Used} MB / 予算 {Budget} MB)。",
					_limit, status.usageBytes / kMB, status.budgetBytes / kMB);
			}
		}
		return _limit;
	}
}
