#include <ZnEngine/Sequence/SequenceEvaluation.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		constexpr float kDegreesToRadians{ 3.14159265358979323846f / 180.0f };
	}

	void EvaluateSequence(const ResSequence& sequence, double tick, SequenceEvalOutput& out)
	{
		out.Clear();
		if (!sequence.IsLoaded())
		{
			return;
		}
		const curves::Rate rate{ sequence.TimeRate() };

		for (const SequenceProductTransformTrack& track : sequence.TransformTracks())
		{
			float c[ResSequence::kTransformCurveCount]{};
			for (uint32_t i = 0; i < ResSequence::kTransformCurveCount; ++i)
			{
				c[i] = sequence.EvaluateCurve(track.curveStart + i, tick);
			}
			SequenceTransformWrite write{};
			write.slot = track.slot;
			write.position = Vector3f{ c[0], c[1], c[2] };
			write.rotationDegrees = Vector3f{ c[3], c[4], c[5] };
			// オーサリング(エディタ)と同じ ZXY オイラー角。
			write.rotation = Quaternion::FromEulerZXYEx(c[3] * kDegreesToRadians, c[4] * kDegreesToRadians, c[5] * kDegreesToRadians);
			write.scale = Vector3f{ c[6], c[7], c[8] };
			out.transforms.push_back(write);
		}

		for (const SequenceProductPropertyTrack& track : sequence.PropertyTracks())
		{
			SequenceFieldWrite write{};
			write.slot = track.slot;
			write.componentTypeId = track.componentTypeId;
			write.fieldId = track.fieldId;
			write.valueKind = track.valueKind;
			write.channelCount = static_cast<uint8_t>(track.curveCount);
			for (uint32_t i = 0; i < track.curveCount && i < 4; ++i)
			{
				write.values[i] = sequence.EvaluateCurve(track.curveStart + i, tick);
			}
			out.fields.push_back(write);
		}

		// カメラ: [start, end) の区間(start 昇順・重なりなしはロードが保証)。
		for (const SequenceProductCameraCut& cut : sequence.CameraCuts())
		{
			if (tick >= static_cast<double>(cut.start) && tick < static_cast<double>(cut.end))
			{
				out.cameraSlot = cut.slot;
				break;
			}
		}

		// 可視: 可視トラックを持つ slot ごとに、どれかの区間の中なら可視。
		for (const SequenceProductVisibilitySection& section : sequence.VisibilitySections())
		{
			const bool inside{ tick >= static_cast<double>(section.start) && tick < static_cast<double>(section.end) };
			auto it{ std::find_if(out.visibility.begin(), out.visibility.end(),
				[&](const SequenceVisibilityWrite& v) { return v.slot == section.slot; }) };
			if (it == out.visibility.end())
			{
				out.visibility.push_back(SequenceVisibilityWrite{ .slot = section.slot, .visible = inside });
			}
			else
			{
				it->visible = it->visible || inside;
			}
		}

		// AnimClip: 区間内だけ駆動する。クリップ時刻 = clipStartTick + (tick - start) × rate(シーケンスの tick)。
		for (const SequenceProductAnimClipSection& section : sequence.AnimClipSections())
		{
			if (tick < static_cast<double>(section.start) || tick >= static_cast<double>(section.end))
			{
				continue;
			}
			const double clipTicks{ static_cast<double>(section.clipStartTick)
				+ (tick - static_cast<double>(section.start)) * static_cast<double>(section.rate) };
			out.animations.push_back(SequenceAnimDrive{
				.slot = section.slot,
				.clip = section.clip,
				.clipSeconds = static_cast<float>(rate.TicksToSeconds(clipTicks)),
				.loop = section.loop != 0 });
		}
	}

	void CollectSequenceEvents(const Span<const SequenceProductEvent> events, const double prevTick, const double currentTick,
		const int64_t rangeStart, const int64_t rangeEnd, const bool loop, const bool inclusiveEnd, std::vector<SequenceEventRecord>& out)
	{
		if (events.empty() || prevTick == currentTick)
		{
			return; // 区間なし = 発火なし(停止中・seek 直後の静止を含む)
		}
		const auto fire{ [&](const SequenceProductEvent& e)
		{
			out.push_back(SequenceEventRecord{ .nameHash = e.nameHash, .slot = e.slot, .tick = e.tick });
		} };
		const bool forward{ currentTick > prevTick };

		if (!loop || rangeEnd <= rangeStart)
		{
			if (forward)
			{
				for (const SequenceProductEvent& e : events) // tick 昇順 = 時系列順
				{
					const double t{ static_cast<double>(e.tick) };
					if (t >= prevTick && (t < currentTick || (inclusiveEnd && t == currentTick)))
					{
						fire(e);
					}
				}
			}
			else
			{
				for (size_t i = events.size(); i > 0; --i) // 降順 = 逆再生の時系列順
				{
					const SequenceProductEvent& e{ events[i - 1] };
					const double t{ static_cast<double>(e.tick) };
					if (t <= prevTick && (t > currentTick || (inclusiveEnd && t == currentTick)))
					{
						fire(e);
					}
				}
			}
			return;
		}

		// ループ: 範囲 [rangeStart, rangeEnd) を周回ごとに展開(lap × 長さ + 範囲内の位置)。範囲外のイベントは対象外。
		const double length{ static_cast<double>(rangeEnd - rangeStart) };
		const double prevRel{ prevTick - static_cast<double>(rangeStart) };
		const double currentRel{ currentTick - static_cast<double>(rangeStart) };
		const int64_t prevLap{ static_cast<int64_t>(std::floor(prevRel / length)) };
		const int64_t currentLap{ static_cast<int64_t>(std::floor(currentRel / length)) };
		const auto inRange{ [&](const SequenceProductEvent& e) { return e.tick >= rangeStart && e.tick < rangeEnd; } };
		if (forward)
		{
			for (int64_t lap = prevLap; lap <= currentLap; ++lap)
			{
				for (const SequenceProductEvent& e : events)
				{
					const double unwrapped{ static_cast<double>(lap) * length + static_cast<double>(e.tick - rangeStart) };
					if (inRange(e) && unwrapped >= prevRel && unwrapped < currentRel)
					{
						fire(e);
					}
				}
			}
		}
		else
		{
			for (int64_t lap = prevLap; lap >= currentLap; --lap)
			{
				for (size_t i = events.size(); i > 0; --i)
				{
					const SequenceProductEvent& e{ events[i - 1] };
					const double unwrapped{ static_cast<double>(lap) * length + static_cast<double>(e.tick - rangeStart) };
					if (inRange(e) && unwrapped <= prevRel && unwrapped > currentRel)
					{
						fire(e);
					}
				}
			}
		}
	}

	void SequencePlaybackState::Reset(const ResSequence& sequence) noexcept
	{
		rangeStart = 0;
		rangeEnd = std::max<int64_t>(0, sequence.Duration());
		tick = 0.0;
	}

	SequenceStep SequencePlaybackState::Advance(const double deltaSeconds, const curves::Rate rate) noexcept
	{
		SequenceStep step{ .prevTick = tick, .currentTick = tick, .reachedEnd = false };
		if (!playing || playRate == 0.0 || deltaSeconds == 0.0 || rangeEnd <= rangeStart || !rate.IsValid())
		{
			return step;
		}
		const double delta{ rate.SecondsToTicks(deltaSeconds) * playRate };
		const double next{ tick + delta };
		const double start{ static_cast<double>(rangeStart) };
		const double end{ static_cast<double>(rangeEnd) };
		if (loop)
		{
			// 掃引は折り返し前の連続値(イベントの周回展開に使う)、状態は範囲内へ折り返す。
			step.currentTick = next;
			const double length{ end - start };
			const double rel{ next - start };
			tick = start + (rel - std::floor(rel / length) * length);
			return step;
		}
		const double clamped{ std::clamp(next, start, end) };
		if ((delta > 0.0 && next >= end) || (delta < 0.0 && next <= start))
		{
			step.reachedEnd = true;
			playing = false;
		}
		tick = clamped;
		step.currentTick = clamped;
		return step;
	}

	void SequencePlaybackState::Seek(const double newTick) noexcept
	{
		tick = rangeEnd > rangeStart ? std::clamp(newTick, static_cast<double>(rangeStart), static_cast<double>(rangeEnd)) : newTick;
	}
}
