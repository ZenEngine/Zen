#include <ZnEngine/Entity/ComponentFieldBinding.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

// フィールド束縛表(ComponentFieldBindings): 解決は 1 回で毎フレームは直書き、構造変更(除去 / 再追加 / 破棄)で
// 束縛が無効化・再解決されること、Transform の TRS 一括書き込み、ResolveComponentField の戻り。
using namespace zen;

namespace
{
	[[nodiscard]] uint32_t TypeIdOf(const TypeInfo& type) { return type.GetTypeId(); }
}

TEST(ComponentFieldBindingTest, ResolveReturnsOffsetAndSize)
{
	World world{};
	const EntityId id{ world.CreateEntity("probe") };
	auto* probe{ new ReflectionProbeComponent() };
	world.GetEntity(id)->AddComponent(probe);

	const ResolvedComponentField resolved{ ResolveComponentField(world, id,
		TypeIdOf(ReflectionProbeComponent::StaticTypeInfo()), HashReflectedName(u8"_influenceRadius")) };
	ASSERT_TRUE(resolved.IsValid());
	EXPECT_EQ(resolved.component, probe);
	EXPECT_EQ(resolved.size, sizeof(float));
	EXPECT_EQ(resolved.kind, ReflectedKind::Float);
	EXPECT_FLOAT_EQ(*reinterpret_cast<const float*>(reinterpret_cast<const std::byte*>(probe) + resolved.offset), 5.0f);

	// 無いフィールド / 無い型は無効。
	EXPECT_FALSE(ResolveComponentField(world, id, TypeIdOf(ReflectionProbeComponent::StaticTypeInfo()), HashReflectedName(u8"_nope")).IsValid());
	EXPECT_FALSE(ResolveComponentField(world, id, 12345u, HashReflectedName(u8"_influenceRadius")).IsValid());
}

TEST(ComponentFieldBindingTest, BindWriteRead_ThenInvalidateOnRemoveAndRebindOnAdd)
{
	World world{};
	const EntityId id{ world.CreateEntity("probe") };
	Entity* entity{ world.GetEntity(id) };
	auto* probe{ new ReflectionProbeComponent() };
	entity->AddComponent(probe);

	ComponentFieldBindings bindings{ world };
	const uint32_t radius{ bindings.Bind({ id, TypeIdOf(ReflectionProbeComponent::StaticTypeInfo()), HashReflectedName(u8"_influenceRadius") }) };
	EXPECT_TRUE(bindings.IsBound(radius));

	float value{ 7.5f };
	EXPECT_TRUE(bindings.Write(radius, &value, sizeof(value)));
	EXPECT_FLOAT_EQ(probe->GetInfluenceRadius(), 7.5f);
	float read{ 0.0f };
	EXPECT_TRUE(bindings.Read(radius, &read, sizeof(read)));
	EXPECT_FLOAT_EQ(read, 7.5f);
	// サイズ不一致は拒否。
	double wrong{ 1.0 };
	EXPECT_FALSE(bindings.Write(radius, &wrong, sizeof(wrong)));

	// コンポーネント除去 → 束縛は無効(ダングリングへ書かない)。
	entity->DestroyComponent(probe->GetComponentID());
	EXPECT_FALSE(bindings.IsBound(radius));
	EXPECT_FALSE(bindings.Write(radius, &value, sizeof(value)));

	// 再追加 → 次の Write で再解決され、新しいインスタンスへ書く。
	auto* again{ new ReflectionProbeComponent() };
	entity->AddComponent(again);
	value = 3.0f;
	EXPECT_TRUE(bindings.Write(radius, &value, sizeof(value)));
	EXPECT_FLOAT_EQ(again->GetInfluenceRadius(), 3.0f);
}

TEST(ComponentFieldBindingTest, MissingTargetDoesNotRetryUntilStructureChanges_DestroyIsFinal)
{
	World world{};
	const EntityId id{ world.CreateEntity("empty") };
	ComponentFieldBindings bindings{ world };
	const uint32_t index{ bindings.Bind({ id, TypeIdOf(PointLightComponent::StaticTypeInfo()), HashReflectedName(u8"_attenuationRadius") }) };
	EXPECT_FALSE(bindings.IsBound(index)); // 無い = missing
	// 後からコンポーネントが付けば解決される。
	auto* light{ new PointLightComponent() };
	world.GetEntity(id)->AddComponent(light);
	EXPECT_TRUE(bindings.IsBound(index));
	// エンティティ破棄で無効。
	world.DestroyEntity(id);
	EXPECT_FALSE(bindings.IsBound(index));
	float value{ 1.0f };
	EXPECT_FALSE(bindings.Write(index, &value, sizeof(value)));
}

TEST(ComponentFieldBindingTest, TransformWritesTrsInOneCall)
{
	World world{};
	const EntityId id{ world.CreateEntity("t") };
	auto* transform{ new TransformComponent() };
	world.GetEntity(id)->AddComponent(transform);

	ComponentFieldBindings bindings{ world };
	const uint32_t trs{ bindings.BindTransform(id) };
	EXPECT_TRUE(bindings.IsBound(trs));
	const Vector3f translation{ 1.0f, 2.0f, 3.0f };
	const Quaternion rotation{ 0.0f, 0.70710678f, 0.0f, 0.70710678f };
	const Vector3f scale{ 2.0f, 2.0f, 2.0f };
	EXPECT_TRUE(bindings.WriteTransform(trs, translation, rotation, scale));
	EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 2.0f);
	EXPECT_FLOAT_EQ(transform->GetLocalRotation().GetY(), 0.70710678f);
	EXPECT_FLOAT_EQ(transform->GetLocalScale().GetZ(), 2.0f);
	Vector3f t{}, s{};
	Quaternion r{};
	EXPECT_TRUE(bindings.ReadTransform(trs, t, r, s));
	EXPECT_FLOAT_EQ(t.GetX(), 1.0f);
	// Transform エントリへ生バイトは書けない(専用経路のみ)。
	float value{ 0.0f };
	EXPECT_FALSE(bindings.Write(trs, &value, sizeof(value)));
}
