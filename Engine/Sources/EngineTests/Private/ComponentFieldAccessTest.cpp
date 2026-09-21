#include <ZnEngine/Entity/ComponentFieldAccess.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

// 型消去コンポーネントフィールドアクセス(ComponentFieldAccess)を検証する:
// typeId/fieldId(FNV-1a32)での解決・blittable 転送・多相一致・ResourceRef 専用経路・不正入力の拒否。
// これはスクリプト境界(C# 生成アクセサ)の C++ 側実体で、ID の意味論はここで凍結される。
using namespace zen;

namespace
{
	struct FieldAccessWorld final
	{
		World world{};
		EntityHandle id{};
		Entity* entity{ nullptr };

		FieldAccessWorld()
		{
			id = world.CreateEntity("target");
			entity = world.GetEntity(id);
		}
	};

	[[nodiscard]] uint32_t TypeIdOf(const TypeInfo& type) { return type.GetTypeId(); }
}

TEST(ComponentFieldAccessTest, ReadWritePrimitiveAndEnum)
{
	FieldAccessWorld fixture{};
	auto* probe{ new ReflectionProbeComponent() };
	fixture.entity->AddComponent(probe);
	const uint32_t typeId{ TypeIdOf(ReflectionProbeComponent::StaticTypeInfo()) };

	// float の読み書き(実インスタンスへ届いていることを typed アクセサで確認)。
	float radius{ 0.0f };
	EXPECT_TRUE(ReadComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_influenceRadius"), &radius, sizeof(radius)));
	EXPECT_FLOAT_EQ(radius, 5.0f);
	radius = 12.5f;
	EXPECT_TRUE(WriteComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_influenceRadius"), &radius, sizeof(radius)));
	EXPECT_FLOAT_EQ(probe->GetInfluenceRadius(), 12.5f);

	// enum(uint8 基底)の読み書き。
	uint8_t shape{ 0 };
	EXPECT_TRUE(ReadComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_shape"), &shape, sizeof(shape)));
	EXPECT_EQ(shape, static_cast<uint8_t>(ReflectionProbeShape::Sphere));
	shape = static_cast<uint8_t>(ReflectionProbeShape::Box);
	EXPECT_TRUE(WriteComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_shape"), &shape, sizeof(shape)));
	EXPECT_EQ(probe->GetShape(), ReflectionProbeShape::Box);
}

TEST(ComponentFieldAccessTest, ReadWriteStructAndBool)
{
	FieldAccessWorld fixture{};
	auto* transform{ new TransformComponent() };
	fixture.entity->AddComponent(transform);
	fixture.entity->AddComponent(new AnimationComponent());

	// blittable struct(Vector3f)の書き込みが transform に反映される。
	const uint32_t transformTypeId{ TypeIdOf(TransformComponent::StaticTypeInfo()) };
	Vector3f translation{ 1.0f, 2.0f, 3.0f };
	EXPECT_TRUE(WriteComponentField(fixture.world, fixture.id, transformTypeId,
		HashReflectedName(u8"_translation"), &translation, sizeof(translation)));
	EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 2.0f);

	// bool(1 バイト)。
	const uint32_t animTypeId{ TypeIdOf(AnimationComponent::StaticTypeInfo()) };
	bool loop{ true };
	EXPECT_TRUE(ReadComponentField(fixture.world, fixture.id, animTypeId,
		HashReflectedName(u8"_loop"), &loop, sizeof(loop)));
	EXPECT_TRUE(loop);
	loop = false;
	EXPECT_TRUE(WriteComponentField(fixture.world, fixture.id, animTypeId,
		HashReflectedName(u8"_loop"), &loop, sizeof(loop)));
	EXPECT_FALSE(fixture.entity->FindComponentByType<AnimationComponent>()->Loop());
}

TEST(ComponentFieldAccessTest, PolymorphicMatchAndBaseField)
{
	FieldAccessWorld fixture{};
	fixture.entity->AddComponent(new PointLightComponent());

	// 基底型 ID(LightComponent)でも派生インスタンスに一致し、基底宣言のフィールドへ届く。
	const uint32_t baseTypeId{ TypeIdOf(LightComponent::StaticTypeInfo()) };
	EXPECT_TRUE(HasComponentByTypeId(fixture.world, fixture.id, baseTypeId));
	float intensity{ 0.0f };
	EXPECT_TRUE(ReadComponentField(fixture.world, fixture.id, baseTypeId,
		HashReflectedName(u8"_intensity"), &intensity, sizeof(intensity)));

	// 派生型 ID 経由でも基底フィールドは FindFieldInHierarchy で解決される。
	const uint32_t derivedTypeId{ TypeIdOf(PointLightComponent::StaticTypeInfo()) };
	intensity = 250.0f;
	EXPECT_TRUE(WriteComponentField(fixture.world, fixture.id, derivedTypeId,
		HashReflectedName(u8"_intensity"), &intensity, sizeof(intensity)));
	EXPECT_FLOAT_EQ(fixture.entity->FindComponentByType<LightComponent>()->GetIntensity(), 250.0f);
}

TEST(ComponentFieldAccessTest, AssetRefRoundTripViaDedicatedPath)
{
	FieldAccessWorld fixture{};
	fixture.entity->AddComponent(new StaticMeshComponent());
	const uint32_t typeId{ TypeIdOf(StaticMeshComponent::StaticTypeInfo()) };
	const uint32_t fieldId{ HashReflectedName(u8"_mesh") };

	// ResourceRef は汎用転送を拒否し(所有ハンドル)、専用経路のみ許す。
	Guid guid{ 0x1234ull, 0x5678ull };
	EXPECT_FALSE(WriteComponentField(fixture.world, fixture.id, typeId, fieldId, &guid, sizeof(guid)));
	EXPECT_TRUE(WriteComponentAssetRef(fixture.world, fixture.id, typeId, fieldId, guid));
	Guid readBack{};
	EXPECT_TRUE(ReadComponentAssetRef(fixture.world, fixture.id, typeId, fieldId, readBack));
	EXPECT_EQ(readBack, guid);
	EXPECT_EQ(fixture.entity->FindComponentByType<StaticMeshComponent>()->Mesh().GetResourceId(), guid);
}

TEST(ComponentFieldAccessTest, RejectsInvalidInputsDeterministically)
{
	FieldAccessWorld fixture{};
	fixture.entity->AddComponent(new ReflectionProbeComponent());
	const uint32_t typeId{ TypeIdOf(ReflectionProbeComponent::StaticTypeInfo()) };
	float value{ 1.0f };
	double wrongSize{ 1.0 };

	// サイズ不一致・未知フィールド・未知型・コンポーネント不在・非 EntityComponent 型はすべて false。
	EXPECT_FALSE(WriteComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_influenceRadius"), &wrongSize, sizeof(wrongSize)));
	EXPECT_FALSE(ReadComponentField(fixture.world, fixture.id, typeId,
		HashReflectedName(u8"_doesNotExist"), &value, sizeof(value)));
	EXPECT_FALSE(ReadComponentField(fixture.world, fixture.id, 0xDEADBEEFu,
		HashReflectedName(u8"_influenceRadius"), &value, sizeof(value)));
	// 不在型は false(Transform は RequireComponent の自動追加で存在するため AnimationComponent で見る)。
	EXPECT_FALSE(HasComponentByTypeId(fixture.world, fixture.id,
		TypeIdOf(AnimationComponent::StaticTypeInfo())));
	EXPECT_FALSE(HasComponentByTypeId(fixture.world, EntityHandle{}, typeId));

	// 動的配列(Vector kind)フィールドは汎用転送不可。
	fixture.entity->AddComponent(new StaticMeshComponent());
	EXPECT_FALSE(ReadComponentField(fixture.world, fixture.id,
		TypeIdOf(MeshComponent::StaticTypeInfo()), HashReflectedName(u8"_overrideMaterials"),
		&value, sizeof(value)));
}

TEST(ComponentFieldAccessTest, RequireComponentAutoAddsTransform)
{
	// ZNCLASS(RequireComponent = TransformComponent) の自動追加: 素のエンティティへライトを足すと
	// Transform が**先に**生える(基底 LightComponent の宣言が派生 PointLight へ継承される)。
	FieldAccessWorld fixture{};
	EXPECT_EQ(fixture.entity->FindComponentByType<TransformComponent>(), nullptr);

	auto* light{ new PointLightComponent() };
	fixture.entity->AddComponent(light);

	TransformComponent* transform{ fixture.entity->FindComponentByType<TransformComponent>() };
	ASSERT_NE(transform, nullptr);
	// 追加順 = 要求 → 依存(観測者が light を同期する時点で sibling Transform が居る契約)。
	EXPECT_LT(transform->GetComponentHandle().serial, light->GetComponentHandle().serial);

	// 既に持っていれば重複追加しない。
	auto* probe{ new ReflectionProbeComponent() };
	fixture.entity->AddComponent(probe);
	int transformCount{ 0 };
	fixture.entity->ForEachComponent([&](EntityComponent& component)
		{
			if (component.GetTypeInfo().IsChildOf(TransformComponent::StaticTypeInfo()))
			{
				++transformCount;
			}
		});
	EXPECT_EQ(transformCount, 1);
}
