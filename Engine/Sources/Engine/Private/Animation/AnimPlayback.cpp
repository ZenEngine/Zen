#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/AssertionMacros.h>
#include <cmath>

namespace zen
{
	void PlaybackState::Play(const AnimClipData* clip, const AnimPlaySettings& settings)
	{
		// 割り込み snapshot(§2-5): フェード指定があり、かつ「現在の混合結果」(直前評価の local)が
		// あるときだけ。snapshot は静止ポーズ=以後時間進行しない。フェード中の再割り込みでも
		// 直前の混合結果を取り直すので、補間値は連続する(2 スロット差し替えのポップが出ない)。
		if (settings.fade > 0.0f && _lastLocalValid)
		{
			_snapshot.local = _lastLocal.local;
			_snapshot.model.clear();
			_snapshotValid = true;
			_fading = true;
			_fadeDuration = settings.fade;
			_fadeElapsed = 0.0f;
		}
		else
		{
			_snapshotValid = false;
			_fading = false;
			_fadeDuration = 0.0f;
			_fadeElapsed = 0.0f;
		}
		_clip = clip;
		_time = settings.startTime;
		_rate = settings.rate;
		_loop = settings.loop;
	}

	void EvaluateAnimation(const AnimEvalInput& input, AnimEvalOutput& output)
	{
		ZEN_EXPECTS(input.skeleton != nullptr && input.playback != nullptr);
		PlaybackState& state{ *input.playback };
		const SkeletonData& skeleton{ *input.skeleton };

		// 出力スロットの既定値(rootMotion 算出は将来=§2-7)。
		output.rootMotion = RootMotionDelta{};
		output.events.clear();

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
			SampleClip(*state._clip, skeleton, state._remap,
				MakeFrameTime(*state._clip, state._time, state._loop), output.pose);
		}
		else
		{
			SampleBindPose(skeleton, output.pose);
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

		// ClipMarker 発火(§2-6)。掃引区間 prevTime→_time をループ展開して判定する。
		if (state._clip != nullptr && !state._clip->markers.empty())
		{
			// 非 loop の末端クランプ到達フレームは端ちょうどのマーカーも含める(以後は区間が空=再発火しない)。
			const bool inclusiveEnd{ !state._loop
				&& (state._time >= state._clip->duration || state._time <= 0.0f) };
			CollectAnimEvents(
				Span<const AnimClipMarker>{ state._clip->markers.data(), state._clip->markers.size() },
				prevTime, state._time, state._clip->duration, state._loop, inclusiveEnd,
				activeWeight, output.events);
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
