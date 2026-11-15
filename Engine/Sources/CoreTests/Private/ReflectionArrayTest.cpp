#include <cstddef>
#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Misc/AssetTypeId.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>

// 動的配列フィールドのリフレクション検証。
// - TArray も std::vector と同じく kind=Vector として reflect されること(両対応)。
// - 要素が ResourceRef(ResourceClass を持つダック型=TResourcePtr 相当)のとき、
//   element.kind=ResourceRef + element.resourceTypeId + resourceAssignFn が入ること
//   (配列に ResXXX を入れる要件の土台)。
namespace
{
	// 資産の型に当たるダック型(wire 型 ID を持つ)。
	struct FakeResource final
	{
		static constexpr zen::AssetTypeId kTypeId{ 0xABCD1234u };
	};

	// TResourcePtr 相当のダック型(ResourceClass + kOwnsResource + SetResourceIdInternal)。型 ID は指している型から読まれる。
	struct FakeResourceRef final
	{
		using ResourceClass = FakeResource;
		static constexpr bool kOwnsResource{ true };
		zen::Guid id{};
		const void* resolved{ nullptr };

		void SetResourceIdInternal(const zen::Guid& newId) noexcept
		{
			id = newId;
			resolved = nullptr;
		}
	};

	struct ArrayFieldProbe
	{
		ZEN_REFLECT_BODY()
		zen::TArray<FakeResourceRef> refs{};
		zen::TArray<float> floats{};
		std::vector<std::int32_t> ints{};
		FakeResourceRef single{};
	};

	ZEN_BEGIN_REFLECT(ArrayFieldProbe)
		ZEN_REFLECT_FIELD(refs)
		ZEN_REFLECT_FIELD(floats)
		ZEN_REFLECT_FIELD(ints)
		ZEN_REFLECT_FIELD(single)
	ZEN_END_REFLECT(ArrayFieldProbe)

	[[nodiscard]] const zen::ReflectedField* FindFieldByName(const zen::TypeInfo& type, std::u8string_view name)
	{
		for (const zen::ReflectedField& field : type.GetFields())
		{
			if (name == field.name)
			{
				return &field;
			}
		}
		return nullptr;
	}

	TEST(ReflectionArrayTest, TArrayOfResourceRefDescribesElement)
	{
		const zen::TypeInfo& type{ ArrayFieldProbe::StaticTypeInfo() };
		const zen::ReflectedField* refs{ FindFieldByName(type, u8"refs") };
		ASSERT_NE(refs, nullptr);

		EXPECT_EQ(refs->type.kind, zen::ReflectedKind::Vector);
		EXPECT_EQ(refs->element.kind, zen::ReflectedKind::ResourceRef);
		EXPECT_EQ(refs->element.resourceTypeId, FakeResource::kTypeId);
		EXPECT_EQ(refs->elementSize, sizeof(FakeResourceRef));
	}

	TEST(ReflectionArrayTest, TArrayAccessorsOperateThroughTypeErasure)
	{
		const zen::TypeInfo& type{ ArrayFieldProbe::StaticTypeInfo() };
		const zen::ReflectedField* refs{ FindFieldByName(type, u8"refs") };
		ASSERT_NE(refs, nullptr);
		ASSERT_NE(refs->vectorResizeFn, nullptr);

		ArrayFieldProbe probe{};
		void* fieldAddress{ reinterpret_cast<std::byte*>(&probe) + refs->offset };

		refs->vectorResizeFn(fieldAddress, 3);
		EXPECT_EQ(refs->vectorSizeFn(fieldAddress), 3u);
		EXPECT_EQ(probe.refs.Num(), 3u);

		// data ポインタ + 代入フック越しに要素へ書けること(applier/シリアライザが使う経路)。
		auto* elements{ static_cast<FakeResourceRef*>(refs->vectorDataFn(fieldAddress)) };
		ASSERT_NE(refs->element.resourceAssignFn, nullptr);
		refs->element.resourceAssignFn(&elements[1], zen::Guid{ 42u, 7u });
		EXPECT_EQ(probe.refs[1].id.low, 42u);
		EXPECT_EQ(probe.refs[1].id.high, 7u);

		refs->vectorResizeFn(fieldAddress, 1);
		EXPECT_EQ(probe.refs.Num(), 1u);
	}

	TEST(ReflectionArrayTest, PrimitiveArraysAndSingleRefKeepWorking)
	{
		const zen::TypeInfo& type{ ArrayFieldProbe::StaticTypeInfo() };

		const zen::ReflectedField* floats{ FindFieldByName(type, u8"floats") };
		ASSERT_NE(floats, nullptr);
		EXPECT_EQ(floats->type.kind, zen::ReflectedKind::Vector);
		EXPECT_EQ(floats->element.kind, zen::ReflectedKind::Float);
		EXPECT_EQ(floats->element.resourceTypeId, zen::AssetTypeId{});

		const zen::ReflectedField* ints{ FindFieldByName(type, u8"ints") };
		ASSERT_NE(ints, nullptr);
		EXPECT_EQ(ints->type.kind, zen::ReflectedKind::Vector);
		EXPECT_EQ(ints->element.kind, zen::ReflectedKind::Int32);

		// 単一の ResourceRef はフィールド自身の type に載る(従来どおり)。
		const zen::ReflectedField* single{ FindFieldByName(type, u8"single") };
		ASSERT_NE(single, nullptr);
		EXPECT_EQ(single->type.kind, zen::ReflectedKind::ResourceRef);
		EXPECT_EQ(single->type.resourceTypeId, FakeResource::kTypeId);
	}
}
