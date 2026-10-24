#include <ZnEngine/Entity/ComponentFieldBinding.h>
#include <ZnEngine/Entity/ComponentFieldAccess.h>
#include <ZnEngine/Entity/EntityComponent.h>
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

	/**
	* setter 経由の書き込みを検証する probe。ZNCLASS は付けない(HeaderTool の走査対象外 = 手書きの
	* ZEN_BEGIN_REFLECT)が、並べるマクロは生成コードと同じ形。_value は setter 付き(規約 `Set`+名前 で
	* HeaderTool が紐づけるのと同じ結線)、_raw は setter 無し(直書き経路)。
	*/
	class SetterProbeComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 値の格納**以外**の副作用を持つ setter。型消去の書き込みがここを通ることを観測するための印。
		void SetValue(float value) noexcept
		{
			_value = value;
			++setterCalls;
			MarkChanged();
		}
		[[nodiscard]] float GetValue() const noexcept { return _value; }

		int32_t setterCalls{ 0 };
		float _value{ 0.0f };
		float _raw{ 0.0f };
	};

	ZEN_BEGIN_REFLECT_CLASS(SetterProbeComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_value)
		ZEN_REFLECT_FIELD_SETTER(_value, SetValue)
		ZEN_REFLECT_FIELD(_raw)
	ZEN_END_REFLECT(SetterProbeComponent)
}

TEST(ComponentFieldBindingTest, ResolveReturnsOffsetAndSize)
{
	World world{};
	const EntityHandle id{ world.CreateEntity("probe") };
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
	const EntityHandle id{ world.CreateEntity("probe") };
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
	entity->DestroyComponent(probe->GetComponentHandle());
	world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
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
	const EntityHandle id{ world.CreateEntity("empty") };
	ComponentFieldBindings bindings{ world };
	const uint32_t index{ bindings.Bind({ id, TypeIdOf(PointLightComponent::StaticTypeInfo()), HashReflectedName(u8"_attenuationRadius") }) };
	EXPECT_FALSE(bindings.IsBound(index)); // 無い = missing
	// 後からコンポーネントが付けば解決される。
	auto* light{ new PointLightComponent() };
	world.GetEntity(id)->AddComponent(light);
	EXPECT_TRUE(bindings.IsBound(index));
	// エンティティ破棄で無効。
	world.DestroyEntity(id);
	world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
	EXPECT_FALSE(bindings.IsBound(index));
	float value{ 1.0f };
	EXPECT_FALSE(bindings.Write(index, &value, sizeof(value)));
}

TEST(ComponentFieldBindingTest, TransformWritesTrsInOneCall)
{
	World world{};
	const EntityHandle id{ world.CreateEntity("t") };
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

// setter を持つフィールドは、型消去の書き込み(束縛表 / ComponentFieldAccess)でも setter を通ること。
// 直書きでは MarkChanged 以外の副作用(物理シェイプの再生成など)が丸ごと飛ぶため。
TEST(ComponentFieldBindingTest, WriteRoutesThroughSetterWhenDeclared)
{
	World world{};
	const EntityHandle id{ world.CreateEntity("probe") };
	auto* probe{ new SetterProbeComponent() };
	world.GetEntity(id)->AddComponent(probe);

	const uint32_t typeId{ TypeIdOf(SetterProbeComponent::StaticTypeInfo()) };
	const ResolvedComponentField withSetter{ ResolveComponentField(world, id, typeId, HashReflectedName(u8"_value")) };
	ASSERT_TRUE(withSetter.IsValid());
	EXPECT_NE(withSetter.setterFn, nullptr);
	const ResolvedComponentField withoutSetter{ ResolveComponentField(world, id, typeId, HashReflectedName(u8"_raw")) };
	ASSERT_TRUE(withoutSetter.IsValid());
	EXPECT_EQ(withoutSetter.setterFn, nullptr);

	// 単発の書き込み(探索あり)。
	float value{ 4.0f };
	EXPECT_TRUE(WriteComponentField(world, id, typeId, HashReflectedName(u8"_value"), &value, sizeof(value)));
	EXPECT_FLOAT_EQ(probe->GetValue(), 4.0f);
	EXPECT_EQ(probe->setterCalls, 1); // 直書きではなく setter を通った

	// setter の無いフィールドは直書き(副作用の観測値は動かない)。
	value = 9.0f;
	EXPECT_TRUE(WriteComponentField(world, id, typeId, HashReflectedName(u8"_raw"), &value, sizeof(value)));
	EXPECT_FLOAT_EQ(probe->_raw, 9.0f);
	EXPECT_EQ(probe->setterCalls, 1);

	// 束縛表(解決 1 回・毎フレーム書き)も同じ経路を通る。
	ComponentFieldBindings bindings{ world };
	const uint32_t bound{ bindings.Bind({ id, typeId, HashReflectedName(u8"_value") }) };
	value = 5.0f;
	EXPECT_TRUE(bindings.Write(bound, &value, sizeof(value)));
	EXPECT_FLOAT_EQ(probe->GetValue(), 5.0f);
	EXPECT_EQ(probe->setterCalls, 2);

	// 読みは常に直読み(setter は「フィールドに値を格納する」ことが規約 = フィールドが真実の保持者)。
	float read{ 0.0f };
	EXPECT_TRUE(bindings.Read(bound, &read, sizeof(read)));
	EXPECT_FLOAT_EQ(read, 5.0f);
}
