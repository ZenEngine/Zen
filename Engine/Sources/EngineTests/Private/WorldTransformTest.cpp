#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>

#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>

#include <ZnCore/Math/MathUtility.h>

// エンティティ階層の TRS 合成(ComputeWorldTransform)と逆合成(ToLocalTransform)の数学検証。
namespace
{
	zen::EntityHandle MakeEntity(zen::World& world, const char* name,
		const zen::Vector3f& translation,
		const zen::Quaternion& rotation = zen::Quaternion::Identity,
		const zen::Vector3f& scale = zen::Vector3f{ 1.0f, 1.0f, 1.0f })
	{
		const zen::EntityHandle id{ world.CreateEntity(name) };
		auto* transform{ new zen::TransformComponent() };
		transform->SetLocalTransform(translation, rotation, scale);
		world.GetEntity(id)->AddComponent(transform);
		return id;
	}

	void ExpectNear(const zen::Vector3f& actual, float x, float y, float z)
	{
		EXPECT_NEAR(actual.GetX(), x, 1e-4f);
		EXPECT_NEAR(actual.GetY(), y, 1e-4f);
		EXPECT_NEAR(actual.GetZ(), z, 1e-4f);
	}

	TEST(WorldTransformTest, TranslationAccumulatesThroughChain)
	{
		zen::World world{};
		const zen::EntityHandle parent{ MakeEntity(world, "parent", zen::Vector3f{ 10.0f, 0.0f, 0.0f }) };
		const zen::EntityHandle child{ MakeEntity(world, "child", zen::Vector3f{ 0.0f, 5.0f, 0.0f }) };
		world.SetParent(child, parent);

		ExpectNear(zen::ComputeWorldTransform(world, child).translation, 10.0f, 5.0f, 0.0f);
	}

	TEST(WorldTransformTest, ParentRotationRotatesChildOffset)
	{
		// 親を Y 軸 +90° 回転: 子のローカル +X オフセットはワールドでは -Z 方向へ回る。
		zen::World world{};
		const zen::Quaternion yaw90{ zen::Quaternion::FromRotationY(zen::Math::Pi / 2.0f) };
		const zen::EntityHandle parent{ MakeEntity(world, "parent", zen::Vector3f{ 0.0f, 0.0f, 0.0f }, yaw90) };
		const zen::EntityHandle child{ MakeEntity(world, "child", zen::Vector3f{ 1.0f, 0.0f, 0.0f }) };
		world.SetParent(child, parent);

		const zen::WorldTransform childWorld{ zen::ComputeWorldTransform(world, child) };
		const zen::Vector3f expected{ yaw90.RotateVector(zen::Vector3f{ 1.0f, 0.0f, 0.0f }) };
		ExpectNear(childWorld.translation, expected.GetX(), expected.GetY(), expected.GetZ());
		// 回転も合成される(子ローカル identity → 子ワールド=親回転)。
		const zen::Vector3f forward{ childWorld.rotation.RotateVector(zen::Vector3f{ 1.0f, 0.0f, 0.0f }) };
		ExpectNear(forward, expected.GetX(), expected.GetY(), expected.GetZ());
	}

	TEST(WorldTransformTest, ParentScaleScalesChildOffsetAndSize)
	{
		zen::World world{};
		const zen::EntityHandle parent{ MakeEntity(world, "parent", zen::Vector3f{ 0.0f, 0.0f, 0.0f },
			zen::Quaternion::Identity, zen::Vector3f{ 2.0f, 2.0f, 2.0f }) };
		const zen::EntityHandle child{ MakeEntity(world, "child", zen::Vector3f{ 1.0f, 1.0f, 1.0f },
			zen::Quaternion::Identity, zen::Vector3f{ 3.0f, 1.0f, 1.0f }) };
		world.SetParent(child, parent);

		const zen::WorldTransform childWorld{ zen::ComputeWorldTransform(world, child) };
		ExpectNear(childWorld.translation, 2.0f, 2.0f, 2.0f);
		ExpectNear(childWorld.scale, 6.0f, 2.0f, 2.0f);
	}

	TEST(WorldTransformTest, EntityWithoutTransformPassesThrough)
	{
		// 中間に TransformComponent を持たないエンティティが挟まっても identity 素通し。
		zen::World world{};
		const zen::EntityHandle parent{ MakeEntity(world, "parent", zen::Vector3f{ 7.0f, 0.0f, 0.0f }) };
		const zen::EntityHandle middle{ world.CreateEntity("middle") }; // transform なし
		const zen::EntityHandle child{ MakeEntity(world, "child", zen::Vector3f{ 0.0f, 3.0f, 0.0f }) };
		world.SetParent(middle, parent);
		world.SetParent(child, middle);

		ExpectNear(zen::ComputeWorldTransform(world, child).translation, 7.0f, 3.0f, 0.0f);
	}

	TEST(WorldTransformTest, ToLocalInvertsCompose)
	{
		// world = Compose(parent, local) ⇒ ToLocalTransform(parent, world) == local(往復)。
		zen::World world{};
		const zen::Quaternion parentRotation{ zen::Quaternion::FromRotationY(zen::Math::Pi / 3.0f) };
		const zen::EntityHandle parent{ MakeEntity(world, "parent", zen::Vector3f{ 5.0f, -2.0f, 1.0f },
			parentRotation, zen::Vector3f{ 2.0f, 2.0f, 2.0f }) };
		const zen::Quaternion localRotation{ zen::Quaternion::FromRotationX(zen::Math::Pi / 5.0f) };
		const zen::EntityHandle child{ MakeEntity(world, "child", zen::Vector3f{ 1.0f, 2.0f, 3.0f },
			localRotation, zen::Vector3f{ 1.5f, 1.0f, 0.5f }) };
		world.SetParent(child, parent);

		const zen::WorldTransform parentWorld{ zen::ComputeWorldTransform(world, parent) };
		const zen::WorldTransform childWorld{ zen::ComputeWorldTransform(world, child) };
		const zen::WorldTransform local{ zen::ToLocalTransform(parentWorld, childWorld) };

		ExpectNear(local.translation, 1.0f, 2.0f, 3.0f);
		ExpectNear(local.scale, 1.5f, 1.0f, 0.5f);
		// 回転の一致は「同じベクトルを同じ向きへ回すか」で判定(q と -q は同じ回転)。
		const zen::Vector3f probe{ 0.3f, 0.5f, 0.7f };
		const zen::Vector3f expected{ localRotation.RotateVector(probe) };
		const zen::Vector3f actual{ local.rotation.RotateVector(probe) };
		ExpectNear(actual, expected.GetX(), expected.GetY(), expected.GetZ());
	}
}
