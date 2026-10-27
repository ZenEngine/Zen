#include <ZnEngine/Entity/EntityAssembly.h>

#include <ZnEngine/Assets/ResourceManager.h>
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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// エンティティ組み立ての単一入口(EntityAssembly)。SceneSync(ZTFS v2 doc)と cooked(PrefabInstantiator)の
// 両経路が同じ規則(型名の振り分け・upsert・スクリプトのアンカー+sink 通知)を通ることをここで固定する。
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
		// 組み立て経路は直接 attach を使わない(値はアンカーが運び、World の通知で届く)。呼ばれたら数えて検出する。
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

		int directAttached{ 0 };

		int attached{ 0 };
		int detachedDirect{ 0 };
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
				EXPECT_EQ(sink->directAttached, 0); // 組み立て経路は直接 attach を使わない
				world.RemoveObserver(*sink);
			}
			world.Subsystems().Deinitialize();
		}
	};
}

TEST(EntityAssemblyTest, ResolvesNativeScriptAndUnknown)
{
	Fixture f{ true };
	EXPECT_NE(ResolveComponentType(f.world, StringView{ u8"TransformComponent" }).native, nullptr);
	EXPECT_TRUE(ResolveComponentType(f.world, StringView{ u8"Game.Probe" }).script);
	EXPECT_TRUE(ResolveComponentType(f.world, StringView{ u8"No.Such.Type" }).IsUnknown());

	// sink が無い World ではスクリプト型も「未知」(= 呼び手が skip する寛容経路)。
	Fixture noSink{ false };
	EXPECT_TRUE(ResolveComponentType(noSink.world, StringView{ u8"Game.Probe" }).IsUnknown());
}

TEST(EntityAssemblyTest, NativeUpsertAppliesDocumentAndDoesNotDuplicate)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const TypeInfo& transformType{ TransformComponent::StaticTypeInfo() };

	EntityComponent* first{ UpsertNativeComponent(entity, transformType) };
	ASSERT_NE(first, nullptr);
	EXPECT_EQ(UpsertNativeComponent(entity, transformType), first); // 再送は同じ実体へ

	ZtfsDoc translation{};
	translation.Fixed32("_x", 1.0f).Fixed32("_y", 2.0f).Fixed32("_z", 3.0f);
	ZtfsDoc doc{};
	doc.Struct("_translation", translation);
	ASSERT_TRUE(ApplyNamedFieldDocument(*first, transformType, doc.Bytes(), f.resources));
	EXPECT_FLOAT_EQ(entity.FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 3.0f);

	// 壊れた doc は何も適用せず false。
	const std::byte garbage[3]{};
	EXPECT_FALSE(ApplyNamedFieldDocument(*first, transformType, Span<const std::byte>{ garbage, sizeof(garbage) }, f.resources));

	EXPECT_TRUE(DetachNativeComponent(entity, transformType));
	EXPECT_EQ(entity.FindComponentByType<TransformComponent>(), nullptr);
	EXPECT_FALSE(DetachNativeComponent(entity, transformType));
}

// String 欄(衝突プリセット名など)も document から写る。2026-10-27 まで ApplyTaggedValue が String を捨てていて、PIE だけ
// プリセット名が解けず(生値 0 = 全部 Ignore)コインやギミックに当たらなかった(#54 の根本原因)。空文字の上書きも効く。
TEST(EntityAssemblyTest, NativeUpsertAppliesStringFields)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const TypeInfo& colliderType{ BoxColliderComponent::StaticTypeInfo() };
	EntityComponent* component{ UpsertNativeComponent(entity, colliderType) };
	ASSERT_NE(component, nullptr);

	ASSERT_TRUE(ApplyNamedFieldDocument(*component, colliderType, ZtfsDoc{}.Utf8("_collisionPreset", "OverlapAll").Bytes(), f.resources));
	const BoxColliderComponent* const collider{ entity.FindComponentByType<BoxColliderComponent>() };
	ASSERT_NE(collider, nullptr);
	EXPECT_TRUE(collider->CollisionPreset().Equals(StringView{ u8"OverlapAll" }));

	ASSERT_TRUE(ApplyNamedFieldDocument(*component, colliderType, ZtfsDoc{}.Utf8("_collisionPreset", "").Bytes(), f.resources));
	EXPECT_TRUE(collider->CollisionPreset().IsEmpty());
}

TEST(EntityAssemblyTest, ScriptAttachIsUpsertAndNotifiesSink)
{
	Fixture f{ true };
	const EntityHandle id{ f.world.CreateEntity("scripted") };
	Entity& entity{ *f.world.GetEntity(id) };
	const std::byte fields[2]{ std::byte{ 1 }, std::byte{ 2 } };

	ScriptComponent* anchor{ AttachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }, Span<const std::byte>{ fields, 2 }) };
	ASSERT_NE(anchor, nullptr);
	EXPECT_EQ(anchor->GetScriptType(), u8"Game.Probe");
	EXPECT_EQ(f.sink->attached, 1);
	EXPECT_EQ(f.sink->lastFieldsSize, 2u);

	// 同型の再送(プロパティ編集)はアンカーを増やさず、通知だけ再度届く。
	EXPECT_EQ(AttachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }, {}), anchor);
	int anchors{ 0 };
	entity.ForEachComponent([&](EntityComponent& c) { anchors += Cast<ScriptComponent>(&c) != nullptr ? 1 : 0; });
	EXPECT_EQ(anchors, 1);
	EXPECT_EQ(f.sink->attached, 2);

	// 切り離し: アンカー破棄(managed への detach は WorldObserver 経由=直接通知は使わない)。
	EXPECT_TRUE(DetachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }));
	EXPECT_EQ(entity.FindComponentByType<ScriptComponent>(), nullptr);
	EXPECT_EQ(f.sink->detachedDirect, 0);
	// アンカーが無い状態の detach は保険の直接通知。
	EXPECT_TRUE(DetachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }));
	EXPECT_EQ(f.sink->detachedDirect, 1);
}

TEST(EntityAssemblyTest, ScriptAttachWithoutSinkKeepsAnchorOnly)
{
	Fixture f{ false };
	const EntityHandle id{ f.world.CreateEntity("scripted") };
	Entity& entity{ *f.world.GetEntity(id) };
	ASSERT_NE(AttachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }, {}), nullptr);
	EXPECT_NE(entity.FindComponentByType<ScriptComponent>(), nullptr);
	EXPECT_TRUE(DetachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" }));
	EXPECT_FALSE(DetachScriptComponent(f.world, id, entity, StringView{ u8"Game.Probe" })); // アンカーも sink も無い
}

TEST(EntityAssemblyTest, ScriptIndividualsAreAnchors_SameTypeCanBeAttachedTwice)
{
	// スクリプトの個体 = アンカー(ScriptComponent)。同じ Entity に同じスクリプト型を複数付けられ、値の再送は個体を名指す。
	Fixture f{ true };
	const EntityHandle id{ f.world.CreateEntity("e") };
	Entity& entity{ *f.world.GetEntity(id) };
	const StringView type{ u8"Game.Probe" };
	const auto anchorCount = [&entity]()
	{
		int count{ 0 };
		entity.ForEachComponent([&](EntityComponent& component) { count += Cast<ScriptComponent>(&component) != nullptr ? 1 : 0; });
		return count;
	};

	// 新しい個体として 2 回(エディタ同期の「初めて見るコンポーネント id」/ cooked の record)。
	const ScriptComponent* first{ AttachScriptComponent(f.world, id, entity, type, {}, ComponentHandle{}, /*createNew*/ true) };
	const ScriptComponent* second{ AttachScriptComponent(f.world, id, entity, type, {}, ComponentHandle{}, /*createNew*/ true) };
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_NE(first, second);
	EXPECT_EQ(anchorCount(), 2);
	EXPECT_EQ(f.sink->lastAnchor, second->GetComponentHandle());

	// 個体を名指した再送 = その個体の更新(アンカーは増えない。sink へも同じアンカーが届く)。
	EXPECT_EQ(AttachScriptComponent(f.world, id, entity, type, {}, first->GetComponentHandle()), first);
	EXPECT_EQ(anchorCount(), 2);
	EXPECT_EQ(f.sink->lastAnchor, first->GetComponentHandle());

	// 個体 id を持たない呼び出し側(互換)= その型の最初の 1 個への upsert。
	EXPECT_EQ(AttachScriptComponent(f.world, id, entity, type, {}), first);
	EXPECT_EQ(anchorCount(), 2);

	// アンカーだけ先に作る入口(cooked の spawn が全個体を先に作るために使う)は値を持たない: 追加の通知は 1 回届くが値は空
	// (購読者は既定値のインスタンスを作り、値は後の AttachScriptComponent → OnScriptValuesChanged で届く)。
	const int attachedBefore{ f.sink->attached };
	const ScriptComponent* third{ CreateScriptAnchor(entity, type) };
	ASSERT_NE(third, nullptr);
	EXPECT_EQ(anchorCount(), 3);
	EXPECT_EQ(f.sink->attached, attachedBefore + 1);
	EXPECT_EQ(f.sink->lastAnchor, third->GetComponentHandle());
	EXPECT_EQ(f.sink->lastFieldsSize, 0u);

	// 個体を指定して外す: 残りはそのまま。
	EXPECT_TRUE(DetachComponent(entity, second->GetComponentHandle()));
	EXPECT_EQ(anchorCount(), 2);
}

// 書き戻し(ランタイム → エディタ)の document: WriteNamedFieldDocument の出力は、読み手(ApplyNamedFieldDocument)で
// 別の個体へ適用すると同じ値になる(配列の struct・enum・bool・継承チェーン込み)。wire は C# と同じ名前キーの ZTFS v2。
TEST(EntityAssemblyTest, WrittenDocumentRoundTripsThroughTheReader)
{
	SplineComponent source{};
	SplinePoint point{};
	point.position = Vector3f{ 1.0f, 2.0f, 3.0f };
	point.arriveTangent = Vector3f{ -1.0f, 0.5f, 0.0f };
	point.leaveTangent = Vector3f{ 0.0f, 0.0f, 7.0f };
	point.type = SplinePointType::CurveBreak;
	source.AddPoint(point);
	source.SetClosedLoop(true);

	const std::vector<std::byte> document{ WriteNamedFieldDocument(source, SplineComponent::StaticTypeInfo()) };
	const std::optional<FieldTaggedValue> root{ ParseFieldTagged(Span<const std::byte>{ document.data(), document.size() }) };
	ASSERT_TRUE(root.has_value());
	const FieldTaggedValue* points{ root->Field(u8"_points") };
	ASSERT_NE(points, nullptr);
	EXPECT_EQ(points->Wire(), FieldWire::Array);
	EXPECT_EQ(points->Items().size(), 3u);

	ResourceManager resources{};
	SplineComponent target{};
	target.ClearPoints();
	ASSERT_TRUE(ApplyNamedFieldDocument(target, SplineComponent::StaticTypeInfo(),
		Span<const std::byte>{ document.data(), document.size() }, resources));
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
	const std::vector<std::byte> lightDocument{ WriteNamedFieldDocument(light, PointLightComponent::StaticTypeInfo()) };
	PointLightComponent lightTarget{};
	ASSERT_TRUE(ApplyNamedFieldDocument(lightTarget, PointLightComponent::StaticTypeInfo(),
		Span<const std::byte>{ lightDocument.data(), lightDocument.size() }, resources));
	EXPECT_FLOAT_EQ(lightTarget.GetIntensity(), 123.0f);
}

// ---- 言語境界の golden(C# ZenEditor.Tests/ComponentFieldsGoldenTests.cs の GoldenHex と同一) ----
// ランタイム → エディタの書き戻し document(WriteNamedFieldDocument)は、C# StructValueTaggedCodec が同じ値を書いた
// バイト列と一致する。割れたら wire が変わった = 両言語を同時に直すこと。
TEST(EntityAssemblyTest, WrittenDocumentMatchesCSharpGolden)
{
	constexpr const char* kGoldenHex{
		"5A54465302000B5F636C6F7365644C6F6F70010101075F706F696E7473088D02020783010D61727269766554616E67656E74071B025F78040400000000025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400000000025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400000000025F79040400000000025F7A04040000000004747970650201000783010D61727269766554616E67656E74071B025F78040400008040025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400008040025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400008040025F79040400000000025F7A0404000000000474797065020106" };
	SplineComponent spline{}; // 既定の 2 点(+X へ 4m)
	spline.SetPointType(1, SplinePointType::Linear);
	spline.SetClosedLoop(true);
	const std::vector<std::byte> document{ WriteNamedFieldDocument(spline, SplineComponent::StaticTypeInfo()) };
	std::string hex{};
	constexpr char kDigits[]{ "0123456789ABCDEF" };
	for (const std::byte b : document)
	{
		hex.push_back(kDigits[static_cast<uint8_t>(b) >> 4]);
		hex.push_back(kDigits[static_cast<uint8_t>(b) & 0xF]);
	}
	EXPECT_EQ(hex, std::string{ kGoldenHex });
}
