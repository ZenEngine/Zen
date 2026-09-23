#include <ZnEngine/Gameplay/PlayerStart.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>

#include <gtest/gtest.h>

// プレイヤー開始地点(マーカ)の検索規則。engine 側はここまでで、**誰も湧かさない**:
//  - 無効化した地点は選ばれない(消さずに残せる)
//  - 番号一致 > 誰でも可(-1)の優先順位
//  - 返す transform は階層を合成したワールド TRS(親の下に置いても正しい位置が出る)
namespace zen::test
{
	namespace
	{
		/** Transform + PlayerStart を持つエンティティを 1 個作る。 */
		EntityHandle MakeStart(World& world, const std::string& name, const Vector3f& position,
			const int32_t playerIndex, const bool enabled = true)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			Entity* const entity{ world.GetEntity(id) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const start{ new PlayerStartComponent{} };
			start->SetPlayerIndex(playerIndex);
			start->SetEnabled(enabled);
			entity->AddComponent(start);
			return id;
		}

		TEST(PlayerStartTest, ExactPlayerIndexWinsOverAnyIndex)
		{
			World world{};
			MakeStart(world, "AnyStart", Vector3f{ 1.0f, 0.0f, 0.0f }, kAnyPlayerStartIndex);
			const EntityHandle player1{ MakeStart(world, "Player1Start", Vector3f{ 2.0f, 0.0f, 0.0f }, 1) };

			// 登録順では「誰でも可」が先だが、番号が一致する地点を優先する。
			PlayerStartPoint point{};
			ASSERT_TRUE(FindPlayerStart(world, 1, point));
			EXPECT_EQ(point.entity, player1);
			EXPECT_FLOAT_EQ(point.transform.translation.GetX(), 2.0f);

			// 一致が無い番号は「誰でも可」へ落ちる。
			PlayerStartPoint fallback{};
			ASSERT_TRUE(FindPlayerStart(world, 3, fallback));
			EXPECT_FLOAT_EQ(fallback.transform.translation.GetX(), 1.0f);
		}

		TEST(PlayerStartTest, DisabledStartsAreNeverChosen)
		{
			World world{};
			MakeStart(world, "Blocked", Vector3f{ 1.0f, 0.0f, 0.0f }, 0, /*enabled*/ false);

			PlayerStartPoint point{};
			EXPECT_FALSE(FindPlayerStart(world, 0, point));
			EXPECT_EQ(point.entity, EntityHandle{}) << "見つからないときは out を触らない";

			TArray<PlayerStartPoint> points{};
			CollectPlayerStarts(world, kAnyPlayerStartIndex, points);
			EXPECT_TRUE(points.IsEmpty());
		}

		TEST(PlayerStartTest, CollectReturnsMatchesInRegistrationOrder)
		{
			World world{};
			MakeStart(world, "Any", Vector3f{ 1.0f, 0.0f, 0.0f }, kAnyPlayerStartIndex);
			MakeStart(world, "Player0", Vector3f{ 2.0f, 0.0f, 0.0f }, 0);
			MakeStart(world, "Player1", Vector3f{ 3.0f, 0.0f, 0.0f }, 1);

			// 番号 0: 「誰でも可」と「0」の 2 件が、置いた順で返る(選び方はゲーム側の責務)。
			TArray<PlayerStartPoint> forPlayer0{};
			CollectPlayerStarts(world, 0, forPlayer0);
			ASSERT_EQ(forPlayer0.Num(), 2u);
			EXPECT_FLOAT_EQ(forPlayer0[0].transform.translation.GetX(), 1.0f);
			EXPECT_FLOAT_EQ(forPlayer0[1].transform.translation.GetX(), 2.0f);

			// 番号を問わなければ全部。
			TArray<PlayerStartPoint> all{};
			CollectPlayerStarts(world, kAnyPlayerStartIndex, all);
			EXPECT_EQ(all.Num(), 3u);
		}

		TEST(PlayerStartTest, TransformIsComposedThroughTheHierarchy)
		{
			World world{};
			const EntityHandle parent{ world.CreateEntity("Room") };
			auto* const parentTransform{ new TransformComponent{} };
			parentTransform->SetLocalTransform(Vector3f{ 10.0f, 0.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			world.GetEntity(parent)->AddComponent(parentTransform);

			const EntityHandle child{ MakeStart(world, "Start", Vector3f{ 0.0f, 0.0f, 5.0f }, 0) };
			ASSERT_TRUE(world.SetParent(child, parent));

			// ローカルではなくワールド TRS が返る = 親ごと動かしても地点が追従する。
			PlayerStartPoint point{};
			ASSERT_TRUE(FindPlayerStart(world, 0, point));
			EXPECT_FLOAT_EQ(point.transform.translation.GetX(), 10.0f);
			EXPECT_FLOAT_EQ(point.transform.translation.GetZ(), 5.0f);
		}
	}
}
