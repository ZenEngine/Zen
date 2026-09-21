#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/StructuredArchive.h>
#include <ZnJson/JsonSerializer.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

// オブジェクト参照(ReflectedKind::EntityRef / ComponentRef)の構造化アーカイブ(JSON)表現:
//   { "entity": u64 } / { "entity": u64, "component": u64 }
// cook host は「C# が書いた中間 JSON → 実体 → SaveTagged」の 1 往復でこの経路を通る(id は素通し)。
// ZnCore / ZnFileSystem は Entity を知らないので、ここではハンドルの代役で検証する(分類のシグナルは本物と同じ)。
namespace
{
	struct FakeEntityHandle final
	{
		uint64_t raw{ 0 };
	};

	struct FakeComponentHandle final
	{
		uint64_t serial{ 0 };
		uint64_t ownerRaw{ 0 };

		static constexpr bool kIsComponentRef{ true };
		[[nodiscard]] static const zen::TypeInfo* ComponentRefType() noexcept { return nullptr; }
	};
}

template<>
inline constexpr bool zen::kIsReflectedEntityRef<FakeEntityHandle>{ true };

namespace
{
	struct RefProbe
	{
		ZEN_REFLECT_BODY()
		FakeEntityHandle anchor{};
		FakeComponentHandle target{};
		std::vector<FakeEntityHandle> anchors{};
		int32_t plain{ 0 };
	};

	ZEN_BEGIN_REFLECT(RefProbe)
		ZEN_REFLECT_FIELD(anchor)
		ZEN_REFLECT_FIELD(target)
		ZEN_REFLECT_FIELD(anchors)
		ZEN_REFLECT_FIELD(plain)
	ZEN_END_REFLECT(RefProbe)

	/** id をハンドルのビットへそのまま載せる変換器(cook host の RawIdPassthrough と同じ役)。 */
	class Passthrough final : public zen::ObjectRefTranslator
	{
	public:
		[[nodiscard]] uint64_t SaveEntityRef(const void* handle) override
		{
			return static_cast<const FakeEntityHandle*>(handle)->raw;
		}
		void LoadEntityRef(void* handle, const uint64_t entityId) override
		{
			static_cast<FakeEntityHandle*>(handle)->raw = entityId;
		}
		void SaveComponentRef(const void* handle, uint64_t& outEntityId, uint64_t& outComponentId) override
		{
			const FakeComponentHandle& value{ *static_cast<const FakeComponentHandle*>(handle) };
			outEntityId = value.ownerRaw;
			outComponentId = value.serial;
		}
		void LoadComponentRef(void* handle, const uint64_t entityId, const uint64_t componentId) override
		{
			FakeComponentHandle& value{ *static_cast<FakeComponentHandle*>(handle) };
			value.ownerRaw = entityId;
			value.serial = componentId;
		}
	};

	TEST(ReflectedObjectRefJsonTest, ReadsIdsFromCookIntermediateJson)
	{
		// C# の PrefabJsonWriter が書く形。
		const zen::String json{ u8R"({
			"anchor": { "entity": 3 },
			"target": { "entity": 3, "component": 30 },
			"anchors": [ { "entity": 1 }, { "entity": 0 } ],
			"plain": 5
		})" };

		RefProbe probe{};
		Passthrough refs{};
		zen::JsonReadOptions options{};
		options.allowMissingFields = true;
		zen::JsonReader reader{ json.ToView(), options };
		ASSERT_TRUE(zen::ReadReflected(reader, &probe, RefProbe::StaticTypeInfo(), &refs));

		EXPECT_EQ(probe.anchor.raw, 3u);
		EXPECT_EQ(probe.target.ownerRaw, 3u);
		EXPECT_EQ(probe.target.serial, 30u);
		ASSERT_EQ(probe.anchors.size(), 2u);
		EXPECT_EQ(probe.anchors[0].raw, 1u);
		EXPECT_EQ(probe.anchors[1].raw, 0u);
		EXPECT_EQ(probe.plain, 5); // 参照の object を読んだ後も、後続のフィールドが正しく読める
	}

	TEST(ReflectedObjectRefJsonTest, WithoutTranslatorHandlesAreUntouched)
	{
		const zen::String json{ u8R"({ "anchor": { "entity": 3 }, "plain": 9 })" };
		RefProbe probe{};
		probe.anchor.raw = 77;
		zen::JsonReadOptions options{};
		options.allowMissingFields = true;
		zen::JsonReader reader{ json.ToView(), options };
		ASSERT_TRUE(zen::ReadReflected(reader, &probe, RefProbe::StaticTypeInfo()));
		EXPECT_EQ(probe.anchor.raw, 77u); // 変換器が無ければ触らない(生の id をハンドルとして書き込まない)
		EXPECT_EQ(probe.plain, 9);
	}

	TEST(ReflectedObjectRefJsonTest, RoundTripsThroughJson)
	{
		RefProbe source{};
		source.anchor.raw = 4;
		source.target = FakeComponentHandle{ 40, 4 };
		source.anchors = { FakeEntityHandle{ 2 }, FakeEntityHandle{ 0 } };
		source.plain = 1;

		Passthrough refs{};
		zen::JsonWriter writer{};
		zen::WriteReflected(writer, &source, RefProbe::StaticTypeInfo(), &refs);
		const zen::JsonResult result{ writer.Finish() };
		ASSERT_TRUE(result.success);

		RefProbe loaded{};
		zen::JsonReadOptions options{};
		options.allowMissingFields = true;
		zen::JsonReader reader{ result.text.ToView(), options };
		ASSERT_TRUE(zen::ReadReflected(reader, &loaded, RefProbe::StaticTypeInfo(), &refs));
		EXPECT_EQ(loaded.anchor.raw, 4u);
		EXPECT_EQ(loaded.target.serial, 40u);
		EXPECT_EQ(loaded.target.ownerRaw, 4u);
		ASSERT_EQ(loaded.anchors.size(), 2u);
		EXPECT_EQ(loaded.anchors[0].raw, 2u);
		EXPECT_EQ(loaded.plain, 1);
	}
}
