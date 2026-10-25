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
		// 描き先 = この World の描画シーンのキュー(そのシーンのビューにだけ出る)。描画の添付が無い World は描かない。
		DebugDrawQueue* const draw{ world.DebugDrawSink() };
		if (draw == nullptr)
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

		// visualizer の対象型ごとに World の型索引を回す(Entity 数に依存しない。Docs/Design/WorldTypeIndex.md §6)。
		// 索引は祖先鎖の全型に登録されているので、基底型(ColliderComponent / LightComponent …)を対象にした visualizer にも
		// 派生型の個体が出る(従来の TypeInfo::IsChildOf 照合と同じ集合)。Visualize は線分を積むだけで World の構造は変えない。
		for (const IComponentVisualizer* visualizer : active)
		{
			const bool everyInstance{ showAll || visualizer->Scope() == ComponentVisualizerScope::AllInstances };
			if (!everyInstance && _selected.empty())
			{
				continue; // 選択中だけ描く visualizer で選択が無い = 回す意味が無い
			}
			for (const EntityComponent* component : world.ComponentsOf(visualizer->TargetType()))
			{
				const EntityHandle owner{ component->GetOwner() };
				const bool selected{ _selected.contains(static_cast<uint64_t>(owner)) };
				if (!everyInstance && !selected)
				{
					continue;
				}
				// world transform は描く個体ごとに計算する(対象の無い Entity には触らない)。
				const WorldTransform transform{ ComputeWorldTransform(world, owner) };
				// 用途分類で囲む = DebugDrawPass がビューのショーフラグと照合できる。
				const DebugDrawCategoryScope categoryScope{ draw, visualizer->Category() };
				visualizer->Visualize(*component, transform, selected, *draw);
			}
		}
	}
}
