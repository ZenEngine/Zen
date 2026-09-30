#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Console/Console.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <memory>
#include <utility>
#include <cstdint>
#include <vector>

namespace zen
{
	// 全体モード。1 が既定 = 各 visualizer の方針(置いた物の印は全個体・範囲は選択中だけ)。
	// 2 = 方針を無視して全個体(プレイ中の world でも出す = デバッグ用)。
	static CVarInt GCVarVisualizeMode(u8"viz.Mode", 1,
		u8"コンポーネント可視化: 0=Off 1=既定(印は全部・範囲は選択中のみ) 2=全部(プレイ中も)(型別トグルは viz.<名前>)");

	WorldDebugVisualizer& WorldDebugVisualizer::Get() noexcept
	{
		static WorldDebugVisualizer instance{};
		return instance;
	}

	void WorldDebugVisualizer::Register(std::unique_ptr<IComponentVisualizer> visualizer)
	{
		if (visualizer != nullptr)
		{
			_visualizers.push_back(std::move(visualizer));
		}
	}

	void WorldDebugVisualizer::SetSelectedEntities(Span<const uint64_t> entityRaws)
	{
		_selected.clear();
		for (const uint64_t raw : entityRaws)
		{
			if (raw != 0)
			{
				_selected.insert(raw);
			}
		}
	}

	void WorldDebugVisualizer::VisualizeWorld(World& world, const ComponentVisualizeContext& context)
	{
		const int32_t mode{ GCVarVisualizeMode.Get() };
		const bool showAll{ mode == 2 };
		if (mode == 0 || _visualizers.empty() || (!showAll && (context.playWorld || !_editorAttached)))
		{
			return;
		}

		// 有効な visualizer だけ先に絞る(CVar 読み・分類の照合をエンティティループの外へ。スクラッチは
		// メンバ再利用 = フレーム毎のヒープ確保なし)。
		_activeScratch.clear();
		bool anyAllInstances{ false };
		for (const std::unique_ptr<IComponentVisualizer>& visualizer : _visualizers)
		{
			if (!visualizer->IsEnabled()
				|| (context.shownCategories & DebugDrawCategoryBit(visualizer->Category())) == 0)
			{
				continue;
			}
			_activeScratch.push_back(visualizer.get());
			anyAllInstances = anyAllInstances || showAll
				|| visualizer->Scope() == ComponentVisualizerScope::AllInstances;
		}
		if (_activeScratch.empty() || (!anyAllInstances && _selected.empty()))
		{
			return;
		}
		const std::vector<const IComponentVisualizer*>& active{ _activeScratch };

		for (const auto& kv : world.Entities().items())
		{
			const EntityHandle id{ kv.first };
			const uint64_t raw{ static_cast<uint64_t>(id) };
			const bool selected{ _selected.contains(raw) };
			if (!anyAllInstances && !selected)
			{
				continue;
			}
			Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				continue;
			}

			// world transform は「その entity に対象 component があるとき」だけ計算する(遅延)。
			bool transformComputed{ false };
			WorldTransform transform{};
			entity->ForEachComponent([&](EntityComponent& component)
			{
				for (const IComponentVisualizer* visualizer : active)
				{
					if (!selected && !showAll && visualizer->Scope() == ComponentVisualizerScope::SelectedOnly)
					{
						continue;
					}
					if (!component.GetTypeInfo().IsChildOf(visualizer->TargetType()))
					{
						continue;
					}
					if (!transformComputed)
					{
						transform = ComputeWorldTransform(world, id);
						transformComputed = true;
					}
					// 用途分類で囲む = DebugDrawPass がビューのショーフラグと照合できる。
					const DebugDrawCategoryScope categoryScope{ visualizer->Category() };
					visualizer->Visualize(component, transform, selected);
				}
			});
		}
	}
}
