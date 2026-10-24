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

		// ---- removes を先に(同 packet 内で index が再利用されない契約と合わせて、Remove が Upsert を消さない)。 ----
		for (const RemoveObject& remove : update.removes)
		{
			const RenderObjectId id{ remove.object };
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

		// ---- lights ----
		for (const LightUpsert& light : update.lights)
		{
			const RenderObjectId id{ light.object };
			if (!id.IsValid())
			{
				continue;
			}
			if (id.index >= _lights.size())
			{
				_lights.resize(static_cast<size_t>(id.index) + 1);
			}
			LightEntry& entry{ _lights[id.index] };
			if (entry.generation != 0 && entry.generation != id.generation)
			{
				// index を占有しているのは別世代。旧世代宛ての遅着なら捨てる。新世代宛てなら旧を外して差し替える
				// (producer は Remove を先に送る契約なので、ここへ来るのは遅着だけ = 世代が小さい方を捨てる)。
				if (id.generation < entry.generation)
				{
					continue;
				}
				ReleaseLight(entry);
				entry = LightEntry{};
				--_trackedCount;
			}
			const bool acquire{ entry.generation == 0 };
			if (!acquire && entry.kind != light.kind)
			{
				// 同一 ID で種別が変わることは producer 側で起きない(component 型は不変)。防御として作り直す。
				ReleaseLight(entry);
				entry = LightEntry{};
				--_trackedCount;
			}
			if (entry.generation == 0)
			{
				entry.generation = id.generation;
				entry.kind = light.kind;
				++_trackedCount;
				switch (light.kind)
				{
				case RenderLightKind::Point:
					entry.point = _scene.GetPointLightFeature().AcquireLight(light.point, light.castShadows);
					break;
				case RenderLightKind::Spot:
					entry.spot = _scene.GetSpotLightFeature().AcquireLight(light.spot, light.castShadows);
					break;
				default:
					entry.directional = _scene.GetDirectionalLightFeature().AcquireLight(light.directional, light.castShadows);
					break;
				}
			}
			else
			{
				switch (light.kind)
				{
				case RenderLightKind::Point:
					_scene.GetPointLightFeature().UpdateLight(entry.point, light.point, light.castShadows);
					break;
				case RenderLightKind::Spot:
					_scene.GetSpotLightFeature().UpdateLight(entry.spot, light.spot, light.castShadows);
					break;
				default:
					_scene.GetDirectionalLightFeature().UpdateLight(entry.directional, light.directional, light.castShadows);
					break;
				}
			}
		}
		return result;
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
		case RenderLightKind::Point: _scene.GetPointLightFeature().ReleaseLight(entry.point); break;
		case RenderLightKind::Spot: _scene.GetSpotLightFeature().ReleaseLight(entry.spot); break;
		default: _scene.GetDirectionalLightFeature().ReleaseLight(entry.directional); break;
		}
	}
}
