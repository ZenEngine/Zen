#include <ZnEngine/Entity/EntityAssembly.h>

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PointLightComponent.h>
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
		void OnScriptAttached(EntityHandle, StringView, Span<const std::byte> fields, ComponentHandle anchor) override
		{
			++attached;
			lastFieldsSize = fields.size();
			lastAnchor = anchor;
		}
		void OnScriptDetached(EntityHandle, StringView, ComponentHandle) override { ++detachedDirect; }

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
			}
		}
		~Fixture() { world.Subsystems().Deinitialize(); }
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

	// アンカーだけ先に作る入口(cooked の spawn が全個体を先に作るために使う)は sink を呼ばない。
	const int attachedBefore{ f.sink->attached };
	const ScriptComponent* third{ CreateScriptAnchor(entity, type) };
	ASSERT_NE(third, nullptr);
	EXPECT_EQ(anchorCount(), 3);
	EXPECT_EQ(f.sink->attached, attachedBefore);

	// 個体を指定して外す: 残りはそのまま。
	EXPECT_TRUE(DetachComponent(entity, second->GetComponentHandle()));
	EXPECT_EQ(anchorCount(), 2);
}
