#include <ZnEngine/Entity/ComponentValues.h>

#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h> // ResourceState
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h> // 旧読み口との突き合わせ
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnAsset/FieldTaggedReader.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// Entity を作る入口(World::CreateEntity / Entity::CreateComponent)と部品の値を読む / 書く入口(ReadComponentValues /
// WriteComponentValues)。エディタ同期・cooked の実体化・World の複製が全部この 2 つを通る(Docs/Design/EntityCreationAndValues.md)。
using namespace zen;

namespace
{
	/** ZTFS v2 の最小ライター(テスト用。C# StructValueTaggedCodec と同じ wire)。 */
	class ZtfsDoc final
	{
	public:
		ZtfsDoc()
		{
			const uint8_t header[]{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
			_bytes.insert(_bytes.end(), std::begin(header), std::end(header));
		}

		ZtfsDoc& Fixed32(const char* name, const float value)
		{
			Name(name);
			_bytes.push_back(4); // wire Fixed32
			_bytes.push_back(4); // length
			Raw(&value, sizeof(value));
			return *this;
		}

		/** String フィールド(wire String = UTF-8 のバイト列)。 */
		ZtfsDoc& Utf8(const char* name, const char* text)
		{
			Name(name);
			_bytes.push_back(6); // wire String
			const size_t len{ std::strlen(text) };
			_bytes.push_back(static_cast<uint8_t>(len));
			Raw(text, len);
			return *this;
		}

		/** Struct フィールド(record を入れ子)。 */
		ZtfsDoc& Struct(const char* name, const ZtfsDoc& inner)
		{
			Name(name);
			_bytes.push_back(7); // wire Struct
			const std::vector<uint8_t> record{ inner.Record() };
			_bytes.push_back(static_cast<uint8_t>(record.size()));
			_bytes.insert(_bytes.end(), record.begin(), record.end());
			return *this;
		}

		[[nodiscard]] Span<const std::byte> Bytes() const noexcept
		{
			return Span<const std::byte>{ reinterpret_cast<const std::byte*>(_bytes.data()), _bytes.size() };
		}

	private:
		/** ヘッダを除いた record 部(Struct の入れ子用)。 */
		[[nodiscard]] std::vector<uint8_t> Record() const { return std::vector<uint8_t>{ _bytes.begin() + 6, _bytes.end() }; }

		void Name(const char* name)
		{
			const size_t len{ std::strlen(name) };
			_bytes.push_back(static_cast<uint8_t>(len));
			_bytes.insert(_bytes.end(), name, name + len);
		}
		void Raw(const void* data, const size_t size)
		{
			const auto* p{ static_cast<const uint8_t*>(data) };
			_bytes.insert(_bytes.end(), p, p + size);
		}

		std::vector<uint8_t> _bytes{};
	};

	/** managed 側の代役: 型名の応答と通知の記録。 */
	class RecordingSink final : public ScriptComponentSink
	{
	public:
		explicit RecordingSink(World& world, std::string knownType) : ScriptComponentSink{ world }, _known{ std::move(knownType) } {}

		[[nodiscard]] bool IsScriptType(StringView typeName) const override
		{
			return std::string{ reinterpret_cast<const char*>(typeName.GetData()), typeName.Len() } == _known;
		}
		// 作る / 値の入口は直接 attach を使わない(値はアンカーが運び、World の通知で届く)。呼ばれたら数えて検出する。
		void OnScriptAttached(EntityHandle, StringView, Span<const std::byte>, ComponentHandle) override { ++directAttached; }
		void OnScriptDetached(EntityHandle, StringView, ComponentHandle) override { ++detachedDirect; }

		// managed へ値が届く 2 つの通知(ScriptHost の DeliverScript と同じ受け口)。
		void OnComponentAdded(EntityHandle, Entity&, EntityComponent& component) override
		{
			if (const ScriptComponent* anchor{ Cast<ScriptComponent>(&component) })
			{
				Record(*anchor);
			}
		}
		void OnScriptValuesChanged(EntityHandle, Entity&, ScriptComponent& anchor) override { Record(anchor); }

		void Record(const ScriptComponent& anchor)
		{
			++attached;
			lastFieldsSize = anchor.GetFields().size();
			lastAnchor = anchor.GetComponentHandle();
		}

		int32_t directAttached{ 0 };

		int32_t attached{ 0 };
		int32_t detachedDirect{ 0 };
		size_t lastFieldsSize{ 0 };
		ComponentHandle lastAnchor{}; // 個体の指定(アンカー)が sink まで届いているか

	private:
		std::string _known;
	};

	struct Fixture final
	{
		World world{};
		ResourceManager resources{};
		RecordingSink* sink{ nullptr };

		explicit Fixture(const bool withSink)
		{
			if (withSink)
			{
				sink = new RecordingSink{ world, "Game.Probe" };
				world.Subsystems().RegisterInstance<ScriptComponentSink>(std::unique_ptr<ScriptComponentSink>{ sink });
				EXPECT_TRUE(world.Subsystems().Initialize());
				world.AddObserver(*sink); // 実物(ScriptHost の sink)と同じく World を購読する
			}
		}
		~Fixture()
		{
			if (sink != nullptr)
			{
				EXPECT_EQ(sink->directAttached, 0); // 作る / 値の入口は直接 attach を使わない
				world.RemoveObserver(*sink);
			}
			world.Subsystems().Deinitialize();
		}
	};
}

// 名前 → 部品の型は登録簿の仕事(UE の FindObject<UClass> / C# の Type.GetType)。C++ に無い名前はスクリプト型。
TEST(EntityCreationTest, FindComponentClassResolvesNativeElseScript)
{
	const ComponentClass transform{ FindComponentClass(StringView{ u8"TransformComponent" }) };
	EXPECT_EQ(transform.native, &TransformComponent::StaticTypeInfo());
	EXPECT_FALSE(transform.IsScript());
	const ComponentClass script{ FindComponentClass(StringView{ u8"Game.Probe" }) };
	EXPECT_TRUE(script.IsScript());
	EXPECT_EQ(script.script, u8"Game.Probe");
	EXPECT_FALSE(FindComponentClass(StringView{}).IsValid());
}

// 作る入口は 1 つ。ZNCLASS(DisallowMultiple) は作る側で守る(同じ実型なら既存の個体を返す)。値は作った後で読む。
TEST(EntityCreationTest, CreateComponentKeepsDisallowMultipleAndValuesAreReadAfterward)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const TypeInfo& transformType{ TransformComponent::StaticTypeInfo() };

	EntityComponent* first{ entity.CreateComponent(&transformType) };
	ASSERT_NE(first, nullptr);
	EXPECT_EQ(entity.CreateComponent(&transformType), first); // DisallowMultiple = 2 個目は既存へまとめる

	ZtfsDoc translation{};
	translation.Fixed32("_x", 1.0f).Fixed32("_y", 2.0f).Fixed32("_z", 3.0f);
	ZtfsDoc doc{};
	doc.Struct("_translation", translation);
	ASSERT_TRUE(ReadComponentValues(first, transformType, doc.Bytes(), ComponentValueSource{ nullptr, &f.resources }));
	EXPECT_FLOAT_EQ(entity.FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 3.0f);

	// 壊れた doc は何も適用せず false。
	const std::byte garbage[3]{};
	EXPECT_FALSE(ReadComponentValues(first, transformType, Span<const std::byte>{ garbage, sizeof(garbage) }));

	// ScriptComponent を C++ の型として作ることはできない(どのスクリプトかが無い)。
	EXPECT_EQ(entity.CreateComponent(&ScriptComponent::StaticTypeInfo()), nullptr);
}

// String 欄(衝突プリセット名など)も document から写る。2026-10-27 まで ApplyTaggedValue が String を捨てていて、PIE だけ
// プリセット名が解けず(生値 0 = 全部 Ignore)コインやギミックに当たらなかった(#54 の根本原因)。空文字の上書きも効く。
TEST(ComponentValuesTest, ReadAppliesStringFields)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const TypeInfo& colliderType{ BoxColliderComponent::StaticTypeInfo() };
	EntityComponent* component{ entity.CreateComponent(&colliderType) };
	ASSERT_NE(component, nullptr);

	ASSERT_TRUE(ReadComponentValues(component, colliderType, ZtfsDoc{}.Utf8("_collisionPreset", "OverlapAll").Bytes()));
	const BoxColliderComponent* const collider{ entity.FindComponentByType<BoxColliderComponent>() };
	ASSERT_NE(collider, nullptr);
	EXPECT_TRUE(collider->GetCollisionPreset().Equals(StringView{ u8"OverlapAll" }));

	ASSERT_TRUE(ReadComponentValues(component, colliderType, ZtfsDoc{}.Utf8("_collisionPreset", "").Bytes()));
	EXPECT_TRUE(collider->GetCollisionPreset().IsEmpty());
}

// スクリプトの部品 = アンカー。作ると追加の通知(値は空)、値を読むと値の通知が届く。外すのは破棄だけ(直接通知は使わない)。
TEST(EntityCreationTest, ScriptAnchorIsCreatedThenItsValuesAreRead)
{
	Fixture f{ true };
	const EntityHandle id{ f.world.CreateEntity("scripted") };
	Entity& entity{ *f.world.GetEntity(id) };
	const std::byte fields[2]{ std::byte{ 1 }, std::byte{ 2 } };

	EntityComponent* const created{ entity.CreateComponent(ComponentClass::Script(StringView{ u8"Game.Probe" })) };
	ASSERT_NE(created, nullptr);
	const ScriptComponent* const anchor{ Cast<ScriptComponent>(created) };
	ASSERT_NE(anchor, nullptr);
	EXPECT_EQ(anchor->GetScriptType(), u8"Game.Probe");
	EXPECT_EQ(f.sink->attached, 1);
	EXPECT_EQ(f.sink->lastFieldsSize, 0u);
	EXPECT_EQ(ComponentClassOf(*created), ComponentClass::Script(StringView{ u8"Game.Probe" }));

	ASSERT_TRUE(ReadComponentValues(created, created->GetTypeInfo(), Span<const std::byte>{ fields, 2 }));
	EXPECT_EQ(f.sink->attached, 2);
	EXPECT_EQ(f.sink->lastFieldsSize, 2u);
	EXPECT_EQ(f.sink->lastAnchor, anchor->GetComponentHandle());
	EXPECT_EQ(WriteComponentValues(created, created->GetTypeInfo()).size(), 2u); // アンカーは持っている document を返す

	entity.DestroyComponentImmediate(anchor->GetComponentHandle());
	EXPECT_EQ(entity.FindComponentByType<ScriptComponent>(), nullptr);
	EXPECT_EQ(f.sink->detachedDirect, 0);
}

TEST(EntityCreationTest, ScriptAnchorWithoutSinkKeepsAnchorAndValues)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("scripted") };
	Entity& entity{ *f.world.GetEntity(id) };
	EntityComponent* const anchor{ entity.CreateComponent(ComponentClass::Script(StringView{ u8"Game.Probe" })) };
	ASSERT_NE(anchor, nullptr);
	const std::byte fields[1]{ std::byte{ 9 } };
	ASSERT_TRUE(ReadComponentValues(anchor, anchor->GetTypeInfo(), Span<const std::byte>{ fields, 1 }));
	EXPECT_EQ(Cast<ScriptComponent>(anchor)->GetFields().size(), 1u);
}

// 同じ Entity に同じスクリプト型を複数付けられる(個体 = アンカー)。値を読む相手は個体で決まる。
TEST(EntityCreationTest, ScriptIndividualsAreAnchors_SameTypeCanBeCreatedTwice)
{
	Fixture f{ true };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const ComponentClass type{ ComponentClass::Script(StringView{ u8"Game.Probe" }) };
	const auto anchorCount = [&entity]()
	{
		int32_t count{ 0 };
		entity.ForEachComponent([&](EntityComponent& component) { count += Cast<ScriptComponent>(&component) != nullptr ? 1 : 0; });
		return count;
	};

	EntityComponent* const first{ entity.CreateComponent(type) };
	EntityComponent* const second{ entity.CreateComponent(type) };
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_NE(first, second);
	EXPECT_EQ(anchorCount(), 2);
	EXPECT_EQ(f.sink->lastAnchor, second->GetComponentHandle());

	ASSERT_TRUE(ReadComponentValues(first, first->GetTypeInfo(), {}));
	EXPECT_EQ(anchorCount(), 2);
	EXPECT_EQ(f.sink->lastAnchor, first->GetComponentHandle());

	entity.DestroyComponentImmediate(second->GetComponentHandle());
	EXPECT_EQ(anchorCount(), 1);
}

// Entity を作る入口: 記述どおりに親子・並び・可視・安定キーが入る(部品はまだ無い)。
TEST(EntityCreationTest, CreateEntityFromDescription)
{
	Fixture f{ false };
	const EntityHandle parent{ f.world.CreateEntity("parent") };
	EntitySpawnDesc desc{};
	desc.name = "child";
	desc.parent = parent;
	desc.visible = false;
	desc.hasStableKey = true;
	desc.stableKeyKind = Entity::StableKeyKind::Level;
	desc.stableKey = 42;
	const EntityHandle child{ f.world.CreateEntity(desc) };
	const Entity* const entity{ f.world.GetEntity(child) };
	ASSERT_NE(entity, nullptr);
	EXPECT_EQ(entity->GetName(), "child");
	EXPECT_EQ(entity->GetParent(), parent);
	EXPECT_FALSE(entity->IsVisible());
	EXPECT_EQ(entity->GetStableKeyKind(), Entity::StableKeyKind::Level);
	EXPECT_EQ(entity->GetStableKeyValue(), 42u);
}

// 書き戻し(ランタイム → エディタ)の document: WriteComponentValues の出力は、読み手(ReadComponentValues)で
// 別の個体へ適用すると同じ値になる(配列の struct・enum・bool・継承チェーン込み)。wire は C# と同じ名前キーの ZTFS v2。
TEST(ComponentValuesTest, WrittenDocumentRoundTripsThroughTheReader)
{
	SplineComponent source{};
	SplinePoint point{};
	point.position = Vector3f{ 1.0f, 2.0f, 3.0f };
	point.arriveTangent = Vector3f{ -1.0f, 0.5f, 0.0f };
	point.leaveTangent = Vector3f{ 0.0f, 0.0f, 7.0f };
	point.type = SplinePointType::CurveBreak;
	source.AddPoint(point);
	source.SetClosedLoop(true);

	const std::vector<std::byte> document{ WriteComponentValues(source) };
	const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ document.data(), document.size() }) };
	ASSERT_TRUE(root.has_value());
	const FieldTaggedValue* points{ root->Field(u8"_points") };
	ASSERT_NE(points, nullptr);
	EXPECT_EQ(points->Wire(), FieldWire::Array);
	EXPECT_EQ(points->Items().size(), 3u);

	SplineComponent target{};
	target.ClearPoints();
	ASSERT_TRUE(ReadComponentValues(&target, SplineComponent::StaticTypeInfo(),
		Span<const std::byte>{ document.data(), document.size() }));
	ASSERT_EQ(target.NumPoints(), 3u);
	EXPECT_TRUE(target.IsClosedLoop());
	const SplinePoint& read{ target.Point(2) };
	EXPECT_EQ(read.type, SplinePointType::CurveBreak);
	EXPECT_FLOAT_EQ(read.position.GetY(), 2.0f);
	EXPECT_FLOAT_EQ(read.arriveTangent.GetX(), -1.0f);
	EXPECT_FLOAT_EQ(read.leaveTangent.GetZ(), 7.0f);
	EXPECT_FLOAT_EQ(target.Point(1).position.GetX(), 4.0f); // 既定の 2 点目もそのまま
	EXPECT_NEAR(target.GetLength(), source.GetLength(), 1.0e-5f);

	// 他の型(float・継承した基底のフィールド)も同じ経路。
	PointLightComponent light{};
	light.SetIntensity(123.0f);
	const std::vector<std::byte> lightDocument{ WriteComponentValues(light) };
	PointLightComponent lightTarget{};
	ASSERT_TRUE(ReadComponentValues(&lightTarget, PointLightComponent::StaticTypeInfo(),
		Span<const std::byte>{ lightDocument.data(), lightDocument.size() }));
	EXPECT_FLOAT_EQ(lightTarget.GetIntensity(), 123.0f);
}

// ---- 言語境界の golden(C# ZenEditor.Tests/ComponentFieldsGoldenTests.cs の GoldenHex と同一) ----
// ランタイム → エディタの書き戻し document(WriteComponentValues)は、C# StructValueTaggedCodec が同じ値を書いた
// バイト列と一致する。割れたら wire が変わった = 両言語を同時に直すこと。
TEST(ComponentValuesTest, WrittenDocumentMatchesCSharpGolden)
{
	constexpr const char* kGoldenHex{
		"5A54465302000B5F636C6F7365644C6F6F70010101075F706F696E7473088D02020783010D61727269766554616E67656E74071B025F78040400000000025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400000000025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400000000025F79040400000000025F7A04040000000004747970650201000783010D61727269766554616E67656E74071B025F78040400008040025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400008040025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400008040025F79040400000000025F7A0404000000000474797065020106" };
	SplineComponent spline{}; // 既定の 2 点(+X へ 4m)
	spline.SetPointType(1, SplinePointType::Linear);
	spline.SetClosedLoop(true);
	const std::vector<std::byte> document{ WriteComponentValues(spline) };
	std::string hex{};
	constexpr char kDigits[]{ "0123456789ABCDEF" };
	for (const std::byte b : document)
	{
		hex.push_back(kDigits[static_cast<uint8_t>(b) >> 4]);
		hex.push_back(kDigits[static_cast<uint8_t>(b) & 0xF]);
	}
	EXPECT_EQ(hex, std::string{ kGoldenHex });
}

// ---- cooked の読み口の統一(Docs/Design/PlayPathUnificationPlan.md D1)----
// cooked('ZPFB' v5)・SceneSync・World の複製の値は ZTFS v2 の 1 形式で、読み口は ReadComponentValues 1 つ。
// 旧読み口(LoadTagged)が読めていた kind を**全部**ここで往復させる。抜けると 2026-10-27 の String(#54)と同じ事故になる。
namespace
{
	enum class KindProbeEnum : std::int16_t
	{
		A = -3,
		B = 5,
		C = 300,
	};

	/** 入れ子の struct(中に配列と文字列 = 入れ子の中の Vector も同じ経路か)。 */
	struct KindProbeInner
	{
		ZEN_REFLECT_BODY_VALUE()

		String label{};
		std::vector<int32_t> values{};
	};

	/** 参照先(ComponentRef の相手)。 */
	class KindProbeTarget final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		int32_t _tag{ 0 };
	};

	/** ReflectedKind を全種類(配列の要素の種類も)持つ probe。手書き reflection(生成コードと同じ形)。 */
	class KindProbeComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		bool _bool{ false };
		bool _bit0 : 1 { false };
		bool _bit1 : 1 { false };
		int8_t _i8{ 0 };
		uint8_t _u8{ 0 };
		int16_t _i16{ 0 };
		uint16_t _u16{ 0 };
		int32_t _i32{ 0 };
		uint32_t _u32{ 0 };
		int64_t _i64{ 0 };
		uint64_t _u64{ 0 };
		float _float{ 0.0f };
		double _double{ 0.0 };
		String _string{};
		KindProbeEnum _enum{ KindProbeEnum::A };
		Vector3f _struct{ 0.0f, 0.0f, 0.0f };
		KindProbeInner _inner{};
		TResourcePtr<ResMaterial> _resource{};
		EntityHandle _entity{};
		ComponentHandle _component{};
		std::vector<int32_t> _ints{};
		std::vector<String> _strings{};
		std::vector<KindProbeEnum> _enums{};
		std::vector<Vector3f> _structs{};
		std::vector<TResourcePtr<ResMaterial>> _resources{};
		std::vector<EntityHandle> _entities{};
		std::vector<ComponentHandle> _components{};
	};
}

ZEN_BEGIN_REFLECT_ENUM(KindProbeEnum)
	ZEN_REFLECT_ENUM_VALUE(A)
	ZEN_REFLECT_ENUM_VALUE(B)
	ZEN_REFLECT_ENUM_VALUE(C)
ZEN_END_REFLECT_ENUM(KindProbeEnum)

namespace
{
	ZEN_BEGIN_REFLECT(KindProbeInner)
		ZEN_REFLECT_FIELD(label)
		ZEN_REFLECT_FIELD(values)
	ZEN_END_REFLECT(KindProbeInner)

	ZEN_BEGIN_REFLECT_CLASS(KindProbeTarget)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_tag)
	ZEN_END_REFLECT(KindProbeTarget)

	ZEN_BEGIN_REFLECT_CLASS(KindProbeComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_bool)
		ZEN_REFLECT_BITFIELD(_bit0)
		ZEN_REFLECT_BITFIELD(_bit1)
		ZEN_REFLECT_FIELD(_i8)
		ZEN_REFLECT_FIELD(_u8)
		ZEN_REFLECT_FIELD(_i16)
		ZEN_REFLECT_FIELD(_u16)
		ZEN_REFLECT_FIELD(_i32)
		ZEN_REFLECT_FIELD(_u32)
		ZEN_REFLECT_FIELD(_i64)
		ZEN_REFLECT_FIELD(_u64)
		ZEN_REFLECT_FIELD(_float)
		ZEN_REFLECT_FIELD(_double)
		ZEN_REFLECT_FIELD(_string)
		ZEN_REFLECT_FIELD(_enum)
		ZEN_REFLECT_FIELD(_struct)
		ZEN_REFLECT_FIELD(_inner)
		ZEN_REFLECT_FIELD(_resource)
		ZEN_REFLECT_FIELD(_entity)
		ZEN_REFLECT_FIELD(_component)
		ZEN_REFLECT_FIELD(_ints)
		ZEN_REFLECT_FIELD(_strings)
		ZEN_REFLECT_FIELD(_enums)
		ZEN_REFLECT_FIELD(_structs)
		ZEN_REFLECT_FIELD(_resources)
		ZEN_REFLECT_FIELD(_entities)
		ZEN_REFLECT_FIELD(_components)
	ZEN_END_REFLECT(KindProbeComponent)

	/** src と同じ値か(参照は解決後のハンドルで比べる)。 */
	void ExpectSameValues(const KindProbeComponent& expected, const KindProbeComponent& actual, const char* label)
	{
		SCOPED_TRACE(label);
		EXPECT_EQ(actual._bool, expected._bool);
		EXPECT_EQ(actual._bit0, expected._bit0);
		EXPECT_EQ(actual._bit1, expected._bit1);
		EXPECT_EQ(actual._i8, expected._i8);
		EXPECT_EQ(actual._u8, expected._u8);
		EXPECT_EQ(actual._i16, expected._i16);
		EXPECT_EQ(actual._u16, expected._u16);
		EXPECT_EQ(actual._i32, expected._i32);
		EXPECT_EQ(actual._u32, expected._u32);
		EXPECT_EQ(actual._i64, expected._i64);
		EXPECT_EQ(actual._u64, expected._u64);
		EXPECT_EQ(actual._float, expected._float);
		EXPECT_EQ(actual._double, expected._double);
		EXPECT_EQ(actual._string, expected._string);
		EXPECT_EQ(actual._enum, expected._enum);
		EXPECT_EQ(actual._struct.GetX(), expected._struct.GetX());
		EXPECT_EQ(actual._struct.GetZ(), expected._struct.GetZ());
		EXPECT_EQ(actual._inner.label, expected._inner.label);
		EXPECT_EQ(actual._inner.values, expected._inner.values);
		EXPECT_EQ(actual._resource.GetResourceId(), expected._resource.GetResourceId());
		EXPECT_EQ(actual._entity, expected._entity);
		EXPECT_EQ(actual._component, expected._component);
		EXPECT_EQ(actual._ints, expected._ints);
		EXPECT_EQ(actual._strings, expected._strings);
		EXPECT_EQ(actual._enums, expected._enums);
		ASSERT_EQ(actual._structs.size(), expected._structs.size());
		for (size_t i{ 0 }; i < expected._structs.size(); ++i)
		{
			EXPECT_EQ(actual._structs[i].GetY(), expected._structs[i].GetY());
		}
		ASSERT_EQ(actual._resources.size(), expected._resources.size());
		for (size_t i{ 0 }; i < expected._resources.size(); ++i)
		{
			EXPECT_EQ(actual._resources[i].GetResourceId(), expected._resources[i].GetResourceId());
		}
		EXPECT_EQ(actual._entities, expected._entities);
		EXPECT_EQ(actual._components, expected._components);
	}
}

// probe が ReflectedKind を全部(単独と配列の要素の両方)持っていること = 下の往復が「全 kind」を見ている保証。
// kind を足したら probe にも足す(ここが落ちる)。
TEST(ComponentValuesTest, KindProbeCoversEveryReflectedKind)
{
	std::vector<ReflectedKind> seen{};
	std::vector<ReflectedKind> seenElements{};
	for (const ReflectedField& field : KindProbeComponent::StaticTypeInfo().GetFields())
	{
		seen.push_back(field.type.kind);
		if (field.type.kind == ReflectedKind::Vector)
		{
			seenElements.push_back(field.element.kind);
		}
	}
	const auto has = [](const std::vector<ReflectedKind>& kinds, const ReflectedKind kind)
	{
		return std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
	};
	for (uint8_t k{ static_cast<uint8_t>(ReflectedKind::Bool) }; k <= static_cast<uint8_t>(ReflectedKind::ComponentRef); ++k)
	{
		EXPECT_TRUE(has(seen, static_cast<ReflectedKind>(k))) << "単独フィールドに無い kind: " << static_cast<int32_t>(k);
	}
	for (const ReflectedKind element : { ReflectedKind::Int32, ReflectedKind::String, ReflectedKind::Enum, ReflectedKind::Struct,
			 ReflectedKind::ResourceRef, ReflectedKind::EntityRef, ReflectedKind::ComponentRef })
	{
		EXPECT_TRUE(has(seenElements, element)) << "配列の要素に無い kind: " << static_cast<int32_t>(element);
	}
}

// 全 kind の往復: 値(WriteComponentValues → ReadComponentValues)が元の値と一致し、旧読み口(SaveTagged → LoadTagged)
// で読んだ値とも一致する。参照は cooked local id で運ばれ、spawn の対応表(ObjectRefResolver)でハンドルへ戻る。
TEST(ComponentValuesTest, EveryReflectedKindRoundTripsThroughTheCookedReader)
{
	World world{};
	const EntityHandle a{ world.CreateEntity("a") };
	const EntityHandle b{ world.CreateEntity("b") };
	auto* target{ new KindProbeTarget() };
	world.GetEntity(b)->AddComponent(target);
	const ComponentHandle targetHandle{ target->GetComponentHandle() };
	const Guid red{ 0x1111222233334444ull, 0x5555666677778888ull };
	const Guid blue{ 0x0123456789ABCDEFull, 0xFEDCBA9876543210ull };

	KindProbeComponent src{};
	src._bool = true;
	src._bit0 = false;
	src._bit1 = true;
	src._i8 = -100;
	src._u8 = 250;
	src._i16 = -30000;
	src._u16 = 65000;
	src._i32 = -2000000000;
	src._u32 = 4000000000u;
	src._i64 = -9000000000000000000ll;
	src._u64 = 0xAAAAAAAAAAAAAAAAull; // 2^63 以上(C# は long で持つので負の数として運ぶ)
	src._float = 1.25f;
	src._double = -2.5e100;
	src._string = String{ u8"Pawn" };
	src._enum = KindProbeEnum::C;
	src._struct = Vector3f{ 1.0f, 2.0f, 3.0f };
	src._inner.label = String{ u8"内側" };
	src._inner.values = { 7, -8, 9 };
	src._resource = TResourcePtr<ResMaterial>{ red };
	src._entity = b;
	src._component = targetHandle;
	src._ints = { 1, -2, 3 };
	src._strings = { String{ u8"x" }, String{}, String{ u8"日本語" } };
	src._enums = { KindProbeEnum::B, KindProbeEnum::A };
	src._structs = { Vector3f{ 0.0f, 4.0f, 0.0f }, Vector3f{ 0.0f, -5.0f, 0.0f } };
	src._resources = { TResourcePtr<ResMaterial>{ blue }, TResourcePtr<ResMaterial>{}, TResourcePtr<ResMaterial>{ red } };
	src._entities = { a, EntityHandle{}, b };
	src._components = { targetHandle, ComponentHandle{} };

	// 書き手の対応表(cook が identity → cooked local id にするのと同じ役)。
	ObjectRefResolver writerRefs{};
	writerRefs.RegisterEntity(1, a);
	writerRefs.RegisterEntity(2, b);
	writerRefs.RegisterComponent(7, targetHandle);
	const auto registerReader = [&](ObjectRefResolver& refs)
	{
		refs.RegisterEntity(1, a);
		refs.RegisterEntity(2, b);
		refs.RegisterComponent(7, targetHandle);
	};

	// ZTFS v2(cooked v5 / SceneSync / World の複製と同じ読み口)。参照先を先に登録してから読む(その場で引く)。
	const std::vector<std::byte> document{ WriteComponentValues(src, &writerRefs) };
	KindProbeComponent viaDocument{};
	{
		ObjectRefResolver refs{};
		registerReader(refs);
		ASSERT_TRUE(ReadComponentValues(&viaDocument, KindProbeComponent::StaticTypeInfo(),
			Span<const std::byte>{ document.data(), document.size() }, ComponentValueSource{ &refs, nullptr }));
	}
	ExpectSameValues(src, viaDocument, "ZTFS v2");

	// 旧: タグ付きバイナリ(cooked v4 まで / World の複製の 2026-10-27 までの読み口。今は UI レイアウトだけ)。突き合わせ用。
	BinaryWriter writer{};
	SaveTagged(writer, &src, KindProbeComponent::StaticTypeInfo(), &writerRefs);
	KindProbeComponent viaTagged{};
	{
		const Span<const std::byte> bytes{ writer.GetData() };
		BinaryReader reader{ std::vector<std::byte>{ bytes.begin(), bytes.end() }, 0, 0 };
		ObjectRefResolver refs{};
		ASSERT_TRUE(LoadTagged(reader, &viaTagged, KindProbeComponent::StaticTypeInfo(), &refs));
		registerReader(refs);
		EXPECT_EQ(refs.ResolvePending(), 0u);
	}
	ExpectSameValues(viaTagged, viaDocument, "タグ付きと一致");
}

// cooked の読み口(rootRequests = null)は参照先のロードを要求しない(閉包は ImportMap が運ぶ。依存側から要求すると
// ImportMap 欠落の cook バグを隠す)。ライブ World(rootRequests あり)は要求する。
TEST(ComponentValuesTest, CookedReaderDoesNotRequestAssetRoots)
{
	const Guid red{ 0x1111222233334444ull, 0x5555666677778888ull };
	KindProbeComponent src{};
	src._resource = TResourcePtr<ResMaterial>{ red };
	const std::vector<std::byte> document{ WriteComponentValues(src) };
	const Span<const std::byte> bytes{ document.data(), document.size() };

	ResourceManager resources{};
	KindProbeComponent cooked{};
	ASSERT_TRUE(ReadComponentValues(&cooked, KindProbeComponent::StaticTypeInfo(), bytes));
	EXPECT_EQ(cooked._resource.GetResourceId(), red);
	EXPECT_EQ(resources.GetState(ResourceId{ red }), ResourceState::Unknown);

	KindProbeComponent live{};
	ASSERT_TRUE(ReadComponentValues(&live, KindProbeComponent::StaticTypeInfo(), bytes, ComponentValueSource{ nullptr, &resources }));
	EXPECT_EQ(live._resource.GetResourceId(), red);
	EXPECT_NE(resources.GetState(ResourceId{ red }), ResourceState::Unknown);
}
