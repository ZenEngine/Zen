#include <ZnCore/Math/Vector3.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <gtest/gtest.h>
#include <memory>

// PhysicsCharacter(Jolt CharacterVirtual ラッパ)のヘッドレス検証。固定 dt = 1/60。
// 速度合成(重力/ジャンプ)はテストが行う = ソルバ契約(与えた速度で collide & slide)の検証。
namespace zen
{
	namespace
	{
		constexpr float kFixedDt{ 1.0f / 60.0f };
		constexpr float kRadius{ 0.3f };
		constexpr float kHalfHeight{ 0.6f };
		// 接地時のカプセル中心高さ = 円柱半分 + 半球(supporting volume の余白ぶんの誤差は許容)。
		constexpr float kStandY{ kHalfHeight + kRadius };

		struct CharacterScene final
		{
			PhysicsWorld world{};
			std::unique_ptr<PhysicsCharacter> character{};

			explicit CharacterScene(bool withFloor, const Vector3f& start = Vector3f{ 0.0f, 1.0f, 0.0f })
			{
				if (withFloor)
				{
					PhysicsBodyDesc floor{};
					floor.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
					floor.position = Vector3f{ 0.0f, -1.0f, 0.0f }; // 上面 y=0
					(void)world.CreateBody(floor);
				}
				PhysicsCharacterDesc desc{};
				desc.radius = kRadius;
				desc.halfHeight = kHalfHeight;
				desc.position = start;
				character = std::make_unique<PhysicsCharacter>(world, desc);
			}

			/** 重力積分つきの標準ステップ(水平は希望速度・接地で垂直 0)。 */
			void StepWithVelocity(const Vector3f& horizontal, int stepCount)
			{
				for (int i = 0; i < stepCount; ++i)
				{
					const bool grounded{ character->GetGroundState() == PhysicsGroundState::OnGround };
					float vertical{ grounded ? 0.0f
						: character->GetLinearVelocity().GetY() + world.Gravity().GetY() * kFixedDt };
					character->SetLinearVelocity(Vector3f{ horizontal.GetX(), vertical, horizontal.GetZ() });
					world.Step(kFixedDt);
					character->Update(kFixedDt);
				}
			}
		};
	}

	TEST(PhysicsCharacterTest, FallsAndStandsOnFloor)
	{
		CharacterScene scene{ true, Vector3f{ 0.0f, 2.0f, 0.0f } };
		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 120);
		EXPECT_EQ(scene.character->GetGroundState(), PhysicsGroundState::OnGround);
		EXPECT_NEAR(scene.character->GetPosition().GetY(), kStandY, 0.05f);
		EXPECT_NEAR(scene.character->GetGroundNormal().GetY(), 1.0f, 0.01f);
	}

	TEST(PhysicsCharacterTest, WalksForwardStayingOnGround)
	{
		CharacterScene scene{ true };
		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 60); // 着地
		scene.StepWithVelocity(Vector3f{ 2.0f, 0.0f, 0.0f }, 60); // 2 m/s で 1 秒
		EXPECT_EQ(scene.character->GetGroundState(), PhysicsGroundState::OnGround);
		EXPECT_NEAR(scene.character->GetPosition().GetX(), 2.0f, 0.1f);
		EXPECT_NEAR(scene.character->GetPosition().GetY(), kStandY, 0.05f);
	}

	TEST(PhysicsCharacterTest, SlidesAlongWall)
	{
		CharacterScene scene{ true };
		// x=1 に壁(法線 -X)。斜め(+X,+Z)へ歩くと壁で X が止まり Z 成分だけ進む=壁ずりスライド。
		PhysicsBodyDesc wall{};
		wall.shape.halfExtents = Vector3f{ 0.5f, 2.0f, 50.0f };
		wall.position = Vector3f{ 1.5f + kRadius, 2.0f, 0.0f }; // 壁面 x = 1.0 + kRadius
		(void)scene.world.CreateBody(wall);

		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 60);
		scene.StepWithVelocity(Vector3f{ 2.0f, 0.0f, 2.0f }, 120); // 2 秒
		const Vector3f position{ scene.character->GetPosition() };
		EXPECT_LT(position.GetX(), 1.05f);   // 壁で止まる(壁面 - 半径 = 1.0)
		EXPECT_GT(position.GetZ(), 3.0f);    // Z へは滑って進み続ける(4m 中 3m 以上)
	}

	TEST(PhysicsCharacterTest, WalksUpStairStep)
	{
		CharacterScene scene{ true };
		// 高さ 0.3m の段差(walk stairs の既定 StepUp 0.4m 以内)。段の上面 y=0.3、前面 x=1.0。
		PhysicsBodyDesc step{};
		step.shape.halfExtents = Vector3f{ 1.0f, 0.15f, 50.0f };
		step.position = Vector3f{ 2.0f, 0.15f, 0.0f };
		(void)scene.world.CreateBody(step);

		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 60);
		scene.StepWithVelocity(Vector3f{ 1.5f, 0.0f, 0.0f }, 120); // 段差へ向かって 2 秒
		const Vector3f position{ scene.character->GetPosition() };
		EXPECT_GT(position.GetX(), 1.2f);                    // 段差を越えて前進した
		EXPECT_NEAR(position.GetY(), 0.3f + kStandY, 0.06f); // 段の上に立っている
		EXPECT_EQ(scene.character->GetGroundState(), PhysicsGroundState::OnGround);
	}

	TEST(PhysicsCharacterTest, PushesDynamicBox)
	{
		CharacterScene scene{ true };
		PhysicsBodyDesc box{};
		box.shape.halfExtents = Vector3f{ 0.3f, 0.3f, 0.3f };
		box.motionType = PhysicsMotionType::Dynamic;
		box.massKg = 10.0f;
		box.position = Vector3f{ 1.0f, 0.3f, 0.0f };
		const PhysicsBodyId boxId{ scene.world.CreateBody(box) };

		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 60);
		scene.StepWithVelocity(Vector3f{ 1.5f, 0.0f, 0.0f }, 120); // 箱へ歩き続ける
		Vector3f boxPosition{};
		Quaternion boxRotation{};
		ASSERT_TRUE(scene.world.GetBodyTransform(boxId, boxPosition, boxRotation));
		EXPECT_GT(boxPosition.GetX(), 1.3f); // キャラクターに押されて前へ動いた
	}

	TEST(PhysicsCharacterTest, InAirWithoutFloor)
	{
		CharacterScene scene{ false, Vector3f{ 0.0f, 10.0f, 0.0f } };
		scene.StepWithVelocity(Vector3f{ 0.0f, 0.0f, 0.0f }, 30);
		EXPECT_EQ(scene.character->GetGroundState(), PhysicsGroundState::InAir);
		EXPECT_LT(scene.character->GetPosition().GetY(), 10.0f); // 落下している
		EXPECT_LT(scene.character->GetLinearVelocity().GetY(), -1.0f);
	}
}
