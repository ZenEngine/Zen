#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainPatchComponent.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// コンポーネント可視化(配置ギズモ)の「どの個体を描くか」の規則(WorldDebugVisualizer::VisualizeWorld):
//  - viz.Mode=1(既定): visualizer ごとの方針。AllInstances = 全個体 / SelectedOnly = 選択中だけ
//  - エディタ未接続(スタンドアロン)・プレイ中の world は出さない。viz.Mode=2 だけは両方を無視して全個体
//  - どのビューでも隠れている分類(ショーフラグの和)の visualizer は呼ばない(既定 OFF のコリジョンの発行を省く)
//  - viz.Mode=0 は何も呼ばない
namespace zen::test
{
	namespace
	{
		/** 呼ばれた entity(PlayerStart の番号で識別)を記録するだけの visualizer。 */
		class RecordingVisualizer final : public IComponentVisualizer
		{
		public:
			RecordingVisualizer(const ComponentVisualizerScope scope, const DebugDrawCategory category,
				std::vector<int32_t>& calls) noexcept
				: _scope{ scope }, _category{ category }, _calls{ calls }
			{
			}

			const TypeInfo& TargetType() const override { return PlayerStartComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return true; }
			DebugDrawCategory Category() const override { return _category; }
			ComponentVisualizerScope Scope() const override { return _scope; }
			void Visualize(const EntityComponent& component, const WorldTransform&, const bool, DebugDrawQueue&) const override
			{
				_calls.push_back(static_cast<const PlayerStartComponent&>(component).GetPlayerIndex());
			}

		private:
			ComponentVisualizerScope _scope;
			DebugDrawCategory _category;
			std::vector<int32_t>& _calls;
		};

		EntityHandle MakeMarked(World& world, const int32_t index)
		{
			const EntityHandle id{ world.CreateEntity("Marked" + std::to_string(index)) };
			Entity* const entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent{});
			auto* const start{ new PlayerStartComponent{} };
			start->SetPlayerIndex(index);
			entity->AddComponent(start);
			return id;
		}

		/** viz.Mode をテストの間だけ差し替える(抜けたら既定 1 へ戻す)。 */
		class ScopedVizMode final
		{
		public:
			explicit ScopedVizMode(const char8_t* value)
			{
				ICVar* const cvar{ ConsoleRegistry::Get().FindCVar(u8"viz.Mode") };
				EXPECT_NE(cvar, nullptr);
				if (cvar != nullptr)
				{
					EXPECT_TRUE(cvar->SetFromString(value, CVarSetBy::Console));
				}
			}
			~ScopedVizMode()
			{
				if (ICVar* const cvar{ ConsoleRegistry::Get().FindCVar(u8"viz.Mode") })
				{
					(void)cvar->SetFromString(u8"1", CVarSetBy::Console);
				}
			}
			ScopedVizMode(const ScopedVizMode&) = delete;
			ScopedVizMode& operator=(const ScopedVizMode&) = delete;
		};

		struct Fixture final
		{
			DebugDrawQueue lines{}; // world の描画シーンのキュー役(world より先に作り、後に壊す)
			World world{};
			WorldDebugVisualizer visualizer{};
			std::vector<int32_t> markerCalls{}; // AllInstances(スプライン等の「置いた物の印」役)
			std::vector<int32_t> rangeCalls{};  // SelectedOnly(ライト範囲等の「範囲」役)
			std::vector<int32_t> collisionCalls{}; // AllInstances・Collision 分類
			EntityHandle a{}, b{};

			Fixture()
			{
				visualizer.Register(std::make_unique<RecordingVisualizer>(
					ComponentVisualizerScope::AllInstances, DebugDrawCategory::SplineGizmo, markerCalls));
				visualizer.Register(std::make_unique<RecordingVisualizer>(
					ComponentVisualizerScope::SelectedOnly, DebugDrawCategory::LightGizmo, rangeCalls));
				visualizer.Register(std::make_unique<RecordingVisualizer>(
					ComponentVisualizerScope::AllInstances, DebugDrawCategory::Collision, collisionCalls));
				world.SetDebugDrawSink(&lines);
				a = MakeMarked(world, 1);
				b = MakeMarked(world, 2);
				const uint64_t selected[]{ static_cast<uint64_t>(b) };
				visualizer.SetSelectedEntities(Span<const uint64_t>{ selected, 1 });
			}

			void Clear()
			{
				markerCalls.clear();
				rangeCalls.clear();
				collisionCalls.clear();
			}
		};

		std::vector<int32_t> Sorted(std::vector<int32_t> values)
		{
			std::sort(values.begin(), values.end());
			return values;
		}

		TEST(ComponentVisualizerPolicy, DefaultModeFollowsEachVisualizerScope)
		{
			const ScopedVizMode mode{ u8"1" };
			Fixture f{};
			f.visualizer.SetEditorAttached(true);
			f.visualizer.VisualizeWorld(f.world);

			// 印は選択に関係なく全個体・範囲は選択中(b = 2)だけ。
			EXPECT_EQ(Sorted(f.markerCalls), (std::vector<int32_t>{ 1, 2 }));
			EXPECT_EQ(f.rangeCalls, (std::vector<int32_t>{ 2 }));
			EXPECT_EQ(Sorted(f.collisionCalls), (std::vector<int32_t>{ 1, 2 }));
		}

		TEST(ComponentVisualizerPolicy, WorldWithoutDebugDrawSinkIsNotVisualized)
		{
			// 描画の添付が無い World(描くシーンが無い)には発行しない = 誰も描かない線を積まない・他のシーンへも回らない。
			const ScopedVizMode mode{ u8"2" };
			Fixture f{};
			f.visualizer.SetEditorAttached(true);
			f.world.SetDebugDrawSink(nullptr);
			f.visualizer.VisualizeWorld(f.world);
			EXPECT_TRUE(f.markerCalls.empty());
			EXPECT_TRUE(f.rangeCalls.empty());
			EXPECT_TRUE(f.collisionCalls.empty());
		}

		TEST(ComponentVisualizerPolicy, HiddenCategoriesAreNotVisualized)
		{
			const ScopedVizMode mode{ u8"1" };
			Fixture f{};
			f.visualizer.SetEditorAttached(true);
			// 既定のビュー = コリジョンだけ OFF(ShowFlags::Default)と同じ分類の集合。
			const ComponentVisualizeContext context{
				.shownCategories = ~DebugDrawCategoryBit(DebugDrawCategory::Collision) };
			f.visualizer.VisualizeWorld(f.world, context);

			EXPECT_TRUE(f.collisionCalls.empty());
			EXPECT_EQ(Sorted(f.markerCalls), (std::vector<int32_t>{ 1, 2 }));
			EXPECT_EQ(f.rangeCalls, (std::vector<int32_t>{ 2 }));
		}

		TEST(ComponentVisualizerPolicy, NothingWithoutEditorOrWhilePlaying)
		{
			const ScopedVizMode mode{ u8"1" };
			Fixture f{};
			// エディタ未接続(スタンドアロン起動)= 配置ギズモは出さない。
			f.visualizer.VisualizeWorld(f.world);
			EXPECT_TRUE(f.markerCalls.empty());
			EXPECT_TRUE(f.rangeCalls.empty());

			// 接続していてもプレイ中の world には出さない。
			f.visualizer.SetEditorAttached(true);
			f.visualizer.VisualizeWorld(f.world, ComponentVisualizeContext{ .playWorld = true });
			EXPECT_TRUE(f.markerCalls.empty());
			EXPECT_TRUE(f.rangeCalls.empty());
			EXPECT_TRUE(f.collisionCalls.empty());
		}

		TEST(ComponentVisualizerPolicy, ModeTwoShowsEveryInstanceEvenWhilePlaying)
		{
			const ScopedVizMode mode{ u8"2" };
			Fixture f{};
			f.visualizer.VisualizeWorld(f.world, ComponentVisualizeContext{ .playWorld = true });

			EXPECT_EQ(Sorted(f.markerCalls), (std::vector<int32_t>{ 1, 2 }));
			EXPECT_EQ(Sorted(f.rangeCalls), (std::vector<int32_t>{ 1, 2 })); // 範囲も全個体
		}

		TEST(ComponentVisualizerPolicy, ModeZeroTurnsEverythingOff)
		{
			const ScopedVizMode mode{ u8"0" };
			Fixture f{};
			f.visualizer.SetEditorAttached(true);
			f.visualizer.VisualizeWorld(f.world);

			EXPECT_TRUE(f.markerCalls.empty());
			EXPECT_TRUE(f.rangeCalls.empty());
			EXPECT_TRUE(f.collisionCalls.empty());
		}

		TEST(ComponentVisualizerPolicy, SelectedOnlyVisualizersSkipTheWalkWithoutSelection)
		{
			const ScopedVizMode mode{ u8"1" };
			Fixture f{};
			f.visualizer.SetEditorAttached(true);
			f.visualizer.SetSelectedEntities(Span<const uint64_t>{});
			// 印の分類を全部隠す = 残るのは SelectedOnly だけ。選択が空なら誰も呼ばれない。
			const ComponentVisualizeContext context{ .shownCategories = DebugDrawCategoryBit(DebugDrawCategory::LightGizmo) };
			f.visualizer.VisualizeWorld(f.world, context);
			EXPECT_TRUE(f.rangeCalls.empty());
			EXPECT_TRUE(f.markerCalls.empty());
		}

		// ---- 本番の visualizer(RegisterEngineVisualizers)の方針と分類 ----

		/** 積みかけの線分を分類ごとに数える。 */
		uint32_t CountSegments(const DebugDrawQueue& lines, const DebugDrawCategory category)
		{
			uint32_t count{ 0 };
			for (const DebugLineSegment& segment : lines.Segments())
			{
				count += segment.category == category ? 1u : 0u;
			}
			return count;
		}

		template <typename TComponent>
		EntityHandle MakeWith(World& world, const char* name)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			Entity* const entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent{});
			entity->AddComponent(new TComponent{});
			return id;
		}

		TEST(ComponentVisualizerPolicy, EngineVisualizersUseTheirScopeAndOwnCategory)
		{
			const ScopedVizMode mode{ u8"1" };
			ResourceManager resources{};
			WorldDebugVisualizer visualizer{};
			RegisterEngineVisualizers(visualizer, resources);
			visualizer.SetEditorAttached(true);

			DebugDrawQueue lines{};
			World world{};
			world.SetDebugDrawSink(&lines);
			MakeWith<SplineComponent>(world, "Spline");
			MakeWith<PlayerStartComponent>(world, "Start");
			MakeWith<TerrainPatchComponent>(world, "Patch");
			MakeWith<BoxColliderComponent>(world, "Box");
			const EntityHandle light{ MakeWith<PointLightComponent>(world, "Light") };

			// 何も選んでいない: 置いた物の印(スプライン・開始地点・地形ボリューム・コリジョン)は出る。範囲(ライト)は出ない。
			visualizer.VisualizeWorld(world);
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::SplineGizmo), 0u);
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::PlayerStartGizmo), 0u);
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::TerrainVolumeGizmo), 0u); // スプラインとは別の分類
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::Collision), 0u);
			EXPECT_EQ(CountSegments(lines, DebugDrawCategory::LightGizmo), 0u);

			// ライトを選ぶと範囲が出る。
			lines.Clear();
			const uint64_t selected[]{ static_cast<uint64_t>(light) };
			visualizer.SetSelectedEntities(Span<const uint64_t>{ selected, 1 });
			visualizer.VisualizeWorld(world);
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::LightGizmo), 0u);

			// 既定のビュー(コリジョン OFF)ではコライダーの線を積まない。
			lines.Clear();
			visualizer.VisualizeWorld(world,
				ComponentVisualizeContext{ .shownCategories = ~DebugDrawCategoryBit(DebugDrawCategory::Collision) });
			EXPECT_EQ(CountSegments(lines, DebugDrawCategory::Collision), 0u);
			EXPECT_GT(CountSegments(lines, DebugDrawCategory::SplineGizmo), 0u);
		}
	}
}
