#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// 地形リソースの読み直し(保存 → 再 cook / エディタのライブ cook = RegisterAssetPath → Reload)で、
// 地形の当たり(HeightField Body)が新しい物理高さへ結線し直されること(ProceduralLandscape.md §8.2 (i))。
// Body は結線時の ResTerrain の物理高さから作るので、読み直しを見ないと表示だけ新しく当たりは古いまま残っていた。
// 差し替えの流れは実機と同じ: Reload → 新世代を LoadSync → コンポーネントを新世代へ(描画の結線が SetTerrain で行う)。
namespace zen
{
	namespace
	{
		constexpr uint32_t kW{ 513 }; // 2×2 セクタ
		constexpr float kProbeX{ 64.0f }, kProbeZ{ 64.0f };

		/** 一様な高さ height の地形 product を書く(ResTerrainLoadTest と同じ手順・lodCount 3)。 */
		[[nodiscard]] bool WriteFlatTerrain(const std::u8string& path, const Guid& guid, const float height)
		{
			std::vector<float> field(static_cast<size_t>(kW) * kW, height);
			field[0] = height + 1.0f; // 高さの幅を 0 にしない(量子化の scale)
			const TerrainNodeBuild build{ BuildTerrainNodes(field.data(), kW, kW, nullptr, 2, 2, 3) };
			float mn{}, mx{};
			ComputeTerrainHeightRange(Span<const float>{ field.data(), field.size() }, mn, mx);
			std::vector<TerrainNodeRecord> nodes{ build.nodes };
			std::vector<std::vector<std::byte>> storage{};
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				std::vector<uint16_t> q{};
				float nmn{}, nmx{};
				QuantizeTerrainHeights(Span<const float>{ build.nodeHeights[i].data(), build.nodeHeights[i].size() },
					mn, mx - mn, q, nmn, nmx);
				nodes[i].heightChunk = static_cast<uint32_t>(storage.size());
				storage.emplace_back(reinterpret_cast<const std::byte*>(q.data()),
					reinterpret_cast<const std::byte*>(q.data()) + q.size() * 2);
			}
			std::vector<std::byte> physics{};
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				if (nodes[i].lod != 0) continue;
				const std::vector<float>& src{ build.nodeHeights[i] };
				physics.insert(physics.end(), reinterpret_cast<const std::byte*>(src.data()),
					reinterpret_cast<const std::byte*>(src.data()) + src.size() * sizeof(float));
			}
			const uint32_t physicsChunk{ static_cast<uint32_t>(storage.size()) };
			storage.push_back(std::move(physics));
			std::vector<Span<const std::byte>> bulks{};
			for (const std::vector<std::byte>& b : storage) bulks.emplace_back(b.data(), b.size());
			TerrainProductWriteDesc desc{};
			desc.root.sectorsX = 2;
			desc.root.sectorsZ = 2;
			desc.root.lodCount = 3;
			desc.root.rootCount = build.rootCount;
			desc.root.heightOffset = mn;
			desc.root.heightScale = mx - mn;
			desc.root.physicsChunk = physicsChunk;
			desc.nodes = Span<const TerrainNodeRecord>{ nodes.data(), nodes.size() };
			desc.bulkChunks = Span<const Span<const std::byte>>{ bulks.data(), bulks.size() };
			return WriteTerrainProduct(path.c_str(), guid, desc);
		}

		class TerrainReloadBindingTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_dir = _scratch.Path();
				std::filesystem::create_directories(_dir);
				_manager.RegisterResourceType<ResTerrain>();
				_world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				(void)_world.Subsystems().Initialize();
				_physics = &_world.Subsystems().GetRequired<WorldPhysicsAttachment>();
			}
			void TearDown() override
			{
				_world.Subsystems().Deinitialize();
				std::error_code ec{};
				std::filesystem::remove_all(_dir, ec);
			}

			[[nodiscard]] float HitY()
			{
				PhysicsRayHit hit{};
				if (!_physics->Physics().CastRay(Vector3f{ kProbeX, 500.0f, kProbeZ }, Vector3f{ 0.0f, -1.0f, 0.0f }, 1000.0f, hit))
				{
					return -1.0e9f;
				}
				return hit.position.GetY();
			}

			zen::test::TempDirectory _scratch{ "zen_terrain_reload" }; // 実行ごとに一意(random_seed はシャッフル無しだと 0)
			std::filesystem::path _dir{};
			ResourceManager _manager{};
			World _world{};
			WorldPhysicsAttachment* _physics{ nullptr };
		};
	}

	TEST_F(TerrainReloadBindingTest, ReloadedTerrainRebindsCollisionToNewHeights)
	{
		const ResourceId id{ Guid::Generate() };
		const std::u8string first{ (_dir / "terrain_v1.znasset").u8string() };
		const std::u8string second{ (_dir / "terrain_v2.znasset").u8string() };
		ASSERT_TRUE(WriteFlatTerrain(first, id.value, 10.0f));
		ASSERT_TRUE(WriteFlatTerrain(second, id.value, 20.0f));

		_manager.RegisterAssetPath(id, first);
		TResourcePtr<ResTerrain> v1{ _manager.LoadSync<ResTerrain>(id) };
		ASSERT_TRUE(v1.IsValid());
		ASSERT_TRUE(v1->IsLoaded());

		const EntityHandle entityId{ _world.CreateEntity("Terrain") };
		Entity* entity{ _world.GetEntity(entityId) };
		entity->AddComponent(new TransformComponent{});
		auto* component{ new TerrainComponent{} };
		component->SetTerrain(v1);
		entity->AddComponent(component);
		_world.NotifyEntityReady(entityId);
		_physics->Step(0.0f); // 結線の poll だけ(dt 0 = シミュレーションは進めない)
		EXPECT_NEAR(HitY(), 10.0f, 1.0e-3f);

		// 読み直し(エディタの RegisterAssetPath → Reload と同じ)。旧世代は参照が生かしている間そのまま。
		_manager.RegisterAssetPath(id, second);
		(void)_manager.Reload(id);
		TResourcePtr<ResTerrain> v2{ _manager.LoadSync<ResTerrain>(id) };
		ASSERT_TRUE(v2.IsValid());
		ASSERT_TRUE(v2->IsLoaded());
		ASSERT_NE(v2.Get(), v1.Get()); // 世代ごとの別インスタンス
		_physics->Step(0.0f); // 結線の poll だけ(dt 0 = シミュレーションは進めない)
		EXPECT_NEAR(HitY(), 10.0f, 1.0e-3f); // コンポーネントが旧世代を指している間は古い Body のまま(当たりが消えない)

		component->SetTerrain(v2); // 描画の結線(TerrainRenderBinder::Sync)が行う差し替え
		_physics->Step(0.0f); // 結線の poll だけ(dt 0 = シミュレーションは進めない)
		EXPECT_NEAR(HitY(), 20.0f, 1.0e-3f);
	}
}
