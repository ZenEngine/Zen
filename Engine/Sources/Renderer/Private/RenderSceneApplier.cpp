#include <ZnRenderer/RenderSceneApplier.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderSceneApplier, Info, All);

	RenderSceneApplier::RenderSceneApplier(RenderScene& scene)
		: _scene{ scene }
	{
	}

	RenderSceneApplier::~RenderSceneApplier()
	{
		ReleaseAll();
	}

	RenderSceneUpdateResult RenderSceneApplier::Apply(const RenderSceneUpdate& update)
	{
		RenderSceneUpdateResult result{};
		result.sequence = update.sequence;
		if (update.sceneEpoch != _scene.Epoch())
		{
			// 破棄済み(または別の)scene 宛て。キューを跨いで遅着した packet は丸ごと捨てる。
			result.rejected = true;
			return result;
		}
		// 同一 producer からの packet は単調増加で届く契約(同スレッドの今は常に成立。並行段では
		// キューが FIFO なので保たれる)。逆順は producer 側の採番バグ。sequence=0 は「順序主張なし」
		// (テスト/ツールの手作り packet)で、記録も更新しない = 正規 producer の連番を追い越さない。
		if (update.sequence != 0)
		{
			ZEN_ASSERT_MSG(update.sequence > _lastSequence,
				u8"RenderSceneUpdate の sequence が逆行した({Seq} <= {Last})", update.sequence, _lastSequence);
			_lastSequence = update.sequence;
		}

		// ---- removes を先に(同 packet 内で index が再利用されない契約と合わせて、removes が同 packet の状態を消さない)。 ----
		for (const RenderObjectId id : update.removes)
		{
			if (id.index >= _lights.size())
			{
				continue;
			}
			LightEntry& entry{ _lights[id.index] };
			if (entry.generation != id.generation)
			{
				continue; // 遅着(既に別世代が占有 / 二重 Remove)
			}
			ReleaseLight(entry);
			entry = LightEntry{};
			--_trackedCount;
		}

		// ---- 種類ごとの状態(無ければ作り、あれば置き換える)----
		for (const PointLightState& state : update.pointLights)
		{
			bool acquire{ false };
			if (LightEntry* const entry{ PrepareLightEntry(state.object, LightKind::Point, acquire) })
			{
				if (acquire)
				{
					entry->point = _scene.GetPointLightFeature().AcquireLight(state.light, state.castShadows);
				}
				else
				{
					_scene.GetPointLightFeature().UpdateLight(entry->point, state.light, state.castShadows);
				}
			}
		}
		for (const SpotLightState& state : update.spotLights)
		{
			bool acquire{ false };
			if (LightEntry* const entry{ PrepareLightEntry(state.object, LightKind::Spot, acquire) })
			{
				if (acquire)
				{
					entry->spot = _scene.GetSpotLightFeature().AcquireLight(state.light, state.castShadows);
				}
				else
				{
					_scene.GetSpotLightFeature().UpdateLight(entry->spot, state.light, state.castShadows);
				}
			}
		}
		for (const DirectionalLightState& state : update.directionalLights)
		{
			bool acquire{ false };
			if (LightEntry* const entry{ PrepareLightEntry(state.object, LightKind::Directional, acquire) })
			{
				if (acquire)
				{
					entry->directional = _scene.GetDirectionalLightFeature().AcquireLight(state.light, state.castShadows);
				}
				else
				{
					_scene.GetDirectionalLightFeature().UpdateLight(entry->directional, state.light, state.castShadows);
				}
			}
		}
		return result;
	}

	RenderSceneApplier::LightEntry* RenderSceneApplier::PrepareLightEntry(const RenderObjectId id, const LightKind kind, bool& outAcquire)
	{
		outAcquire = false;
		if (!id.IsValid())
		{
			return nullptr;
		}
		if (id.index >= _lights.size())
		{
			_lights.resize(static_cast<size_t>(id.index) + 1);
		}
		LightEntry& entry{ _lights[id.index] };
		if (entry.generation != 0 && entry.generation != id.generation)
		{
			// index を占有しているのは別世代。旧世代宛ての遅着なら捨てる。新世代宛てなら旧を外して差し替える
			// (producer は removes を先に送る契約なので、ここへ来るのは遅着だけ = 世代が小さい方を捨てる)。
			if (id.generation < entry.generation)
			{
				return nullptr;
			}
			ReleaseLight(entry);
			entry = LightEntry{};
			--_trackedCount;
		}
		if (entry.generation != 0 && entry.kind != kind)
		{
			// 同一 ID で種類が変わることは producer 側で起きない(component 型は不変)。防御として作り直す。
			ReleaseLight(entry);
			entry = LightEntry{};
			--_trackedCount;
		}
		if (entry.generation == 0)
		{
			entry.generation = id.generation;
			entry.kind = kind;
			++_trackedCount;
			outAcquire = true;
		}
		return &entry;
	}

	void RenderSceneApplier::ReleaseAll()
	{
		for (LightEntry& entry : _lights)
		{
			if (entry.generation != 0)
			{
				ReleaseLight(entry);
				entry = LightEntry{};
			}
		}
		_trackedCount = 0;
	}

	void RenderSceneApplier::ReleaseLight(LightEntry& entry)
	{
		switch (entry.kind)
		{
		case LightKind::Point: _scene.GetPointLightFeature().ReleaseLight(entry.point); break;
		case LightKind::Spot: _scene.GetSpotLightFeature().ReleaseLight(entry.spot); break;
		default: _scene.GetDirectionalLightFeature().ReleaseLight(entry.directional); break;
		}
	}
}
