#include <ZnCore/Containers/Span.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnCore/Containers/TempArray.h>
#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cstdint>
#include <cstring>

namespace zen::ui
{
	void UiAnimationClock::DetachSlot(UiTweenTrack& track) noexcept
	{
		if (track.slot != nullptr)
		{
			track.slot->_animating = false;
			track.slot->_clock = nullptr;
			track.slot->_handle = UiAnimationHandle{};
			track.slot = nullptr;
		}
	}

	UiAnimatedValue::~UiAnimatedValue()
	{
		if (_animating && _clock != nullptr)
		{
			_clock->Stop(_handle);
		}
	}

	void UiAnimatedValue::SetImmediate(const Span<const float> value)
	{
		ZEN_ASSERT(value.size() == _count);
		if (_animating && _clock != nullptr)
		{
			_clock->Stop(_handle);
		}
		for (uint32_t i{ 0 }; i < _count; ++i)
		{
			_base[i] = value[i];
		}
	}

	UiAnimationClock::~UiAnimationClock()
	{
		// クロックが先に死ぬ場合(UiRoot 破棄)、スロット側のぶら下がり参照を断つ。
		for (UiTweenTrack& track : _tracks)
		{
			DetachSlot(track);
		}
	}

	void UiAnimationClock::Start(
		UiAnimatedValue& slot, const Span<const float> target, const float duration, const UiEasing easing,
		UiWidget& owner, const bool affectsLayout)
	{
		ZEN_ASSERT(target.size() == slot._count);

		// スナップショット: 今見えている値(稼働中ならブレンド値)から新しい目標へ=中断可能遷移。
		float from[4]{};
		const Span<const float> effective{ slot.Effective() };
		for (uint32_t i{ 0 }; i < slot._count; ++i)
		{
			from[i] = effective[i];
		}

		if (slot._animating && slot._clock != nullptr)
		{
			slot._clock->Stop(slot._handle);
		}

		const UiAnimationHandle handle{ _tracks.emplace() };
		UiTweenTrack* const track{ _tracks.get(handle) };
		track->slot = &slot;
		track->owner = &owner;
		track->self = handle;
		track->elapsed = 0.0f;
		track->duration = duration;
		track->easing = easing;
		track->count = slot._count;
		track->affectsLayout = affectsLayout;
		for (uint32_t i{ 0 }; i < slot._count; ++i)
		{
			track->from[i] = from[i];
			track->to[i] = target[i];
			slot._animated[i] = from[i];
			slot._base[i] = target[i];	// ベース=目標(完了後の値)。Effective は稼働中 _animated を返す
		}
		slot._clock = this;
		slot._handle = handle;
		slot._animating = true;
	}

	void UiAnimationClock::Stop(const UiAnimationHandle handle)
	{
		if (UiTweenTrack* const track{ _tracks.get(handle) })
		{
			DetachSlot(*track);
			_tracks.erase(handle);
		}
	}

	void UiAnimationClock::Tick(const float deltaSeconds)
	{
		if (_tracks.size() == 0)
		{
			return;
		}

		TempArray<UiAnimationHandle> finished;
		for (UiTweenTrack& track : _tracks)
		{
			track.elapsed += deltaSeconds;
			const bool done{ track.duration <= 0.0f || track.elapsed >= track.duration };
			const float eased{ done ? 1.0f : EvaluateEasing(track.easing, track.elapsed / track.duration) };

			if (track.slot != nullptr)
			{
				for (uint32_t i{ 0 }; i < track.count; ++i)
				{
					track.slot->_animated[i] = track.from[i] + (track.to[i] - track.from[i]) * eased;
				}
			}
			if (track.owner != nullptr)
			{
				if (track.affectsLayout)
				{
					track.owner->InvalidateLayout();
				}
				else
				{
					track.owner->InvalidatePaint();
				}
			}
			if (done)
			{
				DetachSlot(track);	// ベースは Start 時に目標値へ設定済み=確定
				finished.Add(track.self);
			}
		}
		for (const UiAnimationHandle handle : finished)
		{
			_tracks.erase(handle);
		}
	}
}
