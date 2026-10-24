#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	void PlaybackState::BeginTransition(const float fade)
	{
		// 割り込み snapshot(§2-5): フェード指定があり、かつ「現在の混合結果」(直前評価の local)が
		// あるときだけ。snapshot は静止ポーズ=以後時間進行しない。フェード中の再割り込みでも
		// 直前の混合結果を取り直すので、補間値は連続する(2 スロット差し替えのポップが出ない)。
		// 再生源がクリップ ⇔ ブレンドスペースで切り替わっても同じ規則(snapshot は混合結果なので源を問わない)。
		if (fade > 0.0f && _lastLocalValid)
		{
			_snapshot.local = _lastLocal.local;
			_snapshot.model.clear();
			_snapshotValid = true;
			_fading = true;
			_fadeDuration = fade;
			_fadeElapsed = 0.0f;
		}
		else
		{
			_snapshotValid = false;
			_fading = false;
			_fadeDuration = 0.0f;
			_fadeElapsed = 0.0f;
		}
	}

	void PlaybackState::Play(const AnimClipData* clip, const AnimPlaySettings& settings)
	{
		BeginTransition(settings.fade);
		_isBlend = false;
		_blendSamples.clear();
		_clip = clip;
		_time = settings.startTime;
		_rate = settings.rate;
		_loop = settings.loop;
	}

	void PlaybackState::PlayBlend(const Span<const AnimBlendSampleInput> samples, const AnimBlendSettings& blend,
		const AnimPlaySettings& settings)
	{
		if (samples.empty())
		{
			Play(nullptr, settings); // サンプル無し = bind ポーズへ
			return;
		}
		BeginTransition(settings.fade);
		_clip = nullptr;
		_isBlend = true;
		_blendSamples.assign(samples.begin(), samples.end());
		_blend = blend;
		_blendTarget = blend.parameter;
		_blendSmoothedValid = false; // 最初の評価は目標値から始める(§4)
		_blendRemaps.clear();        // サンプルの組が変わった = remap を作り直す
		_blendRemapSkeleton = nullptr;
		_blendDebug = AnimBlendDebugInfo{};
		_time = settings.startTime; // 位相
		_rate = settings.rate;
		_loop = settings.loop;
	}

	AnimBlendWeights1D ComputeBlendWeights1D(const Span<const AnimBlendSampleInput> samples, const float parameter)
	{
		ZEN_EXPECTS(!samples.empty());
		AnimBlendWeights1D weights{};
		const size_t last{ samples.size() - 1 };
		if (last == 0 || !(parameter > samples[0].position)) // NaN も下端へ
		{
			weights.lower = weights.upper = 0;
			return weights;
		}
		if (parameter >= samples[last].position)
		{
			weights.lower = weights.upper = static_cast<uint32_t>(last);
			return weights;
		}
		size_t upper{ 1 };
		while (upper < last && samples[upper].position <= parameter)
		{
			++upper;
		}
		const size_t lower{ upper - 1 };
		const float span{ samples[upper].position - samples[lower].position }; // 同位置なし(ロードが検証)= 正
		weights.lower = static_cast<uint32_t>(lower);
		weights.upper = static_cast<uint32_t>(upper);
		weights.upperWeight = (parameter - samples[lower].position) / span;
		if (weights.upperWeight <= 0.0f)
		{
			weights.upper = weights.lower; // ちょうど下の点の上 = 単独
			weights.upperWeight = 0.0f;
		}
		return weights;
	}

	namespace
	{
		/** クリップを時刻でサンプルする(remap は clip×skeleton の組で呼び出し側がキャッシュ)。 */
		void SampleInto(const AnimClipData& clip, const SkeletonData& skeleton, const std::vector<int32_t>& remap,
			const float seconds, const bool loop, AnimPose& outPose)
		{
			SampleClip(clip, skeleton, remap, MakeFrameTime(clip, seconds, loop), outPose);
		}
	}

	void EvaluateAnimation(const AnimEvalInput& input, AnimEvalOutput& output)
	{
		ZEN_EXPECTS(input.skeleton != nullptr && input.playback != nullptr);
		PlaybackState& state{ *input.playback };
		const SkeletonData& skeleton{ *input.skeleton };

		// 出力スロットの既定値(rootMotion 算出は将来=§2-7)。
		output.rootMotion = RootMotionDelta{};
		output.events.clear();

		// ClipMarker の掃引の元(クリップ再生 = そのクリップ / ブレンド = 重みが最大のサンプル)。
		const AnimClipData* markerClip{ nullptr };
		float markerPrevTime{ 0.0f };
		float markerTime{ 0.0f };
		float markerWeight{ 1.0f };
		bool markerAtEnd{ false };

		if (state._isBlend)
		{
			// ---- ブレンドスペース(AnimBlendSpace.md §4)----
			const Span<const AnimBlendSampleInput> samples{ state._blendSamples.data(), state._blendSamples.size() };
			if (state._blendRemapSkeleton != &skeleton || state._blendRemaps.size() != samples.size())
			{
				state._blendRemaps.resize(samples.size());
				for (size_t k = 0; k < samples.size(); ++k)
				{
					state._blendRemaps[k] = samples[k].clip != nullptr
						? BuildClipRemap(*samples[k].clip, skeleton)
						: std::vector<int32_t>{};
				}
				state._blendRemapSkeleton = &skeleton;
			}

			// パラメータの追従(最初の評価は目標値から)。
			if (!state._blendSmoothedValid || state._blend.parameterSmoothing <= 0.0f)
			{
				state._blendSmoothed = state._blendTarget;
				state._blendSmoothedValid = true;
			}
			else if (input.deltaSeconds > 0.0f)
			{
				const float k{ 1.0f - std::exp(-input.deltaSeconds / state._blend.parameterSmoothing) };
				state._blendSmoothed += (state._blendTarget - state._blendSmoothed) * k;
			}
			const float parameter{ state._blendSmoothed };
			const AnimBlendWeights1D weights{ ComputeBlendWeights1D(samples, parameter) };
			const float wUpper{ weights.upperWeight };
			const float wLower{ weights.lower == weights.upper ? 1.0f : 1.0f - wUpper };

			const auto durationOf{ [&](const uint32_t index)
			{
				const AnimClipData* clip{ samples[index].clip };
				return clip != nullptr ? clip->duration : 0.0f;
			} };
			const auto velocityOf{ [&](const uint32_t index)
			{
				const AnimClipData* clip{ samples[index].clip };
				return clip != nullptr ? clip->averageLinearVelocity : 0.0f;
			} };

			// 1 周の長さ = 重みで混ぜた (duration / rate)。速度合わせの倍率は再生速度に掛かる。
			float cycle{ wLower * durationOf(weights.lower) / samples[weights.lower].rate };
			float blendedVelocity{ wLower * velocityOf(weights.lower) * samples[weights.lower].rate };
			if (weights.upper != weights.lower)
			{
				cycle += wUpper * durationOf(weights.upper) / samples[weights.upper].rate;
				blendedVelocity += wUpper * velocityOf(weights.upper) * samples[weights.upper].rate;
			}
			float rateScale{ 1.0f };
			if (state._blend.scaleRateToMatchSpeed && blendedVelocity > 1.0e-3f)
			{
				rateScale = std::clamp(std::fabs(parameter) / blendedVelocity,
					state._blend.rateScaleMin, state._blend.rateScaleMax);
			}

			// 位相の前進(非 loop は [0, 1] でクランプ)。
			const float prevPhase{ state._time };
			if (cycle > 0.0f)
			{
				state._time += input.deltaSeconds * state._rate * rateScale / cycle;
				if (!state._loop)
				{
					state._time = std::clamp(state._time, 0.0f, 1.0f);
				}
			}
			const float phase{ state._time };

			// サンプル(重みが 0 でないものだけ。1D は最大 2 つ)。クリップ未解決のサンプルは bind ポーズ。
			const auto sampleAt{ [&](const uint32_t index, AnimPose& outPose)
			{
				const AnimClipData* clip{ samples[index].clip };
				if (clip == nullptr)
				{
					SampleBindPose(skeleton, outPose);
					return;
				}
				SampleInto(*clip, skeleton, state._blendRemaps[index], phase * clip->duration, state._loop, outPose);
			} };
			sampleAt(weights.lower, output.pose);
			if (weights.upper != weights.lower)
			{
				sampleAt(weights.upper, state._blendScratch);
				BlendPoses(output.pose, state._blendScratch, wUpper, output.pose);
			}

			// マーカーは重みが最大のサンプルだけ(同重みは位置の小さい方)。足音などが 2 重に鳴らない。
			const uint32_t dominant{ weights.upper != weights.lower && wUpper > 0.5f ? weights.upper : weights.lower };
			if (const AnimClipData* clip{ samples[dominant].clip })
			{
				markerClip = clip;
				markerPrevTime = prevPhase * clip->duration;
				markerTime = phase * clip->duration;
				markerWeight = dominant == weights.upper && weights.upper != weights.lower ? wUpper : wLower;
				markerAtEnd = !state._loop && (phase >= 1.0f || phase <= 0.0f);
			}

			state._blendDebug.weights = weights;
			state._blendDebug.targetParameter = state._blendTarget;
			state._blendDebug.smoothedParameter = parameter;
			state._blendDebug.rateScale = rateScale;
			state._blendDebug.cycleSeconds = cycle;
		}
		else
		{
			// ---- 単一クリップ ----
			// 時間前進(非 loop は両端保持=順再生は duration・逆再生は 0 でクランプ)。
			// prevTime→_time が今フレームの掃引区間(イベント判定に使う)。Play() の時刻設定は
			// 掃引を作らない=seek は発火しない(§2-6)。
			const float prevTime{ state._time };
			if (state._clip != nullptr)
			{
				state._time += input.deltaSeconds * state._rate;
				if (!state._loop)
				{
					if (state._time > state._clip->duration)
					{
						state._time = state._clip->duration;
					}
					else if (state._time < 0.0f)
					{
						state._time = 0.0f;
					}
				}
			}

			// アクティブ側サンプル(クリップ無し=bind ポーズ)。
			if (state._clip != nullptr)
			{
				if (state._remapClip != state._clip || state._remapSkeleton != &skeleton)
				{
					state._remap = BuildClipRemap(*state._clip, skeleton);
					state._remapClip = state._clip;
					state._remapSkeleton = &skeleton;
				}
				SampleInto(*state._clip, skeleton, state._remap, state._time, state._loop, output.pose);
				markerClip = state._clip;
				markerPrevTime = prevTime;
				markerTime = state._time;
				// 非 loop の末端クランプ到達フレームは端ちょうどのマーカーも含める(以後は区間が空=再発火しない)。
				markerAtEnd = !state._loop && (state._time >= state._clip->duration || state._time <= 0.0f);
			}
			else
			{
				SampleBindPose(skeleton, output.pose);
			}
		}

		// クロスフェード合成: snapshot(静止)→ アクティブ。フェードは実時間(rate 非依存)。
		// activeWeight = アクティブ側のブレンド重み(イベント記録に添える。§2-6:
		// フェードアウト側=snapshot は時間進行しない静止ポーズなので構造的に発火しない)。
		float activeWeight{ 1.0f };
		if (state._fading)
		{
			state._fadeElapsed += input.deltaSeconds;
			const float weight{ state._fadeDuration > 0.0f
				? (state._fadeElapsed < state._fadeDuration ? state._fadeElapsed / state._fadeDuration : 1.0f)
				: 1.0f };
			// snapshot が使えない(skeleton 差し替えでサイズ不一致等)ときはフェード放棄=即アクティブ。
			const bool blendable{ state._snapshotValid
				&& state._snapshot.local.size() == output.pose.local.size() };
			if (weight < 1.0f && blendable)
			{
				BlendPoses(state._snapshot, output.pose, weight, output.pose);
				activeWeight = weight;
			}
			else
			{
				state._fading = false;
				state._snapshotValid = false;
			}
		}

		// ClipMarker 発火(§2-6)。掃引区間をループ展開して判定する。
		if (markerClip != nullptr && !markerClip->markers.empty())
		{
			CollectAnimEvents(
				Span<const AnimClipMarker>{ markerClip->markers.data(), markerClip->markers.size() },
				markerPrevTime, markerTime, markerClip->duration, state._loop, markerAtEnd,
				markerWeight * activeWeight, output.events);
		}

		// 混合結果を退避(次の割り込み snapshot 元)→ model 合成。
		state._lastLocal.local = output.pose.local;
		state._lastLocal.model.clear();
		state._lastLocalValid = true;
		ComposeModelPose(skeleton, output.pose);
	}

	void CollectAnimEvents(const Span<const AnimClipMarker> markers,
		const float prevTime, const float currentTime, const float duration, const bool loop,
		const bool inclusiveEnd, const float weight, std::vector<AnimEventRecord>& outEvents)
	{
		if (markers.empty() || duration <= 0.0f || prevTime == currentTime)
		{
			return; // 区間なし=発火なし(末端保持・rate=0・seek 直後の静止を含む)
		}
		const auto fire{ [&](const AnimClipMarker& marker)
		{
			outEvents.push_back(AnimEventRecord{
				.markerHash = marker.markerHash, .clipTime = marker.time, .weight = weight });
		} };
		const bool forward{ currentTime > prevTime };

		if (!loop)
		{
			// 非 loop: 時刻は [0, duration] 内(呼び出し側で端クランプ済み)。端ちょうどは inclusiveEnd の
			// クランプ到達フレームだけ含める(次フレームは prev==cur で区間なし=単発保証)。
			if (forward)
			{
				for (const AnimClipMarker& marker : markers) // 昇順=時系列順
				{
					if (marker.time >= prevTime
						&& (marker.time < currentTime || (inclusiveEnd && marker.time == currentTime)))
					{
						fire(marker);
					}
				}
			}
			else
			{
				for (size_t i = markers.size(); i > 0; --i) // 降順=逆再生の時系列順
				{
					const AnimClipMarker& marker{ markers[i - 1] };
					if (marker.time <= prevTime
						&& (marker.time > currentTime || (inclusiveEnd && marker.time == currentTime)))
					{
						fire(marker);
					}
				}
			}
			return;
		}

		// loop: 掃引区間をクリップ長で展開(lap*duration + marker.time)。複数周は複数回、
		// 常に時系列順(逆再生は降順)。時刻は単調(折り返しはサンプル側)なので負値も floor で正しい。
		const int64_t prevLap{ static_cast<int64_t>(std::floor(prevTime / duration)) };
		const int64_t currentLap{ static_cast<int64_t>(std::floor(currentTime / duration)) };
		if (forward)
		{
			for (int64_t lap = prevLap; lap <= currentLap; ++lap)
			{
				const float base{ static_cast<float>(lap) * duration };
				for (const AnimClipMarker& marker : markers)
				{
					const float unwrapped{ base + marker.time };
					if (unwrapped >= prevTime && unwrapped < currentTime)
					{
						fire(marker);
					}
				}
			}
		}
		else
		{
			for (int64_t lap = prevLap; lap >= currentLap; --lap)
			{
				const float base{ static_cast<float>(lap) * duration };
				for (size_t i = markers.size(); i > 0; --i)
				{
					const AnimClipMarker& marker{ markers[i - 1] };
					const float unwrapped{ base + marker.time };
					if (unwrapped <= prevTime && unwrapped > currentTime)
					{
						fire(marker);
					}
				}
			}
		}
	}

	AnimPlaybackHandle AnimPlaybackTable::Register(const uint64_t entityRaw)
	{
		return AnimPlaybackHandle{ .key = _map.emplace(entityRaw) };
	}

	void AnimPlaybackTable::Unregister(const AnimPlaybackHandle handle)
	{
		_map.erase(handle.key); // 世代が進む=同スロット再利用でも旧ハンドルは一致しない
	}

	bool AnimPlaybackTable::IsValid(const AnimPlaybackHandle handle) const noexcept
	{
		return _map.has_key(handle.key);
	}

	const uint64_t* AnimPlaybackTable::Resolve(const AnimPlaybackHandle handle) const noexcept
	{
		return _map.get(handle.key);
	}
}
