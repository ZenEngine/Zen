#include <gtest/gtest.h>

#include "SceneSyncWorldApplier.h" // EditorRuntime/Private(テストだけが覗く。EditorRuntimeTests.sharpmake.cs)

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// エディタ同期の受信側(SceneSyncWorldApplier)= エディタのメッセージ → World への適用。
// 貫く規約: **個体はエディタのコンポーネント id で識別する**(型ではない)。
// - 既知の id = その個体の値の更新 / 初めての id = 同じ型が既にあっても新しい個体 / Detach はその個体だけ
// - id を持たない旧送信側(componentId == 0)だけが「その型の最初の 1 個」
// - 値の中のオブジェクト参照はエディタの id → 実行時ハンドル(相手が後から届いたら、送り直しで入る)
// - スナップショット(BeginLoad〜EndLoad)はスクリプトの attach バッチで括られる
// 描画結線(RenderSceneBinder)は渡さない = GPU もエディタも要らない。
using namespace zen;

namespace
{
	/** 参照プロパティを持つ probe(エディタから届く参照が、同型 2 個のうち指した方へ入ることの確認用)。 */
	class SyncRefHolderComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		EntityHandle _anchor{};
		TComponentHandle<PointLightComponent> _light{};
	};

	ZEN_BEGIN_REFLECT_CLASS(SyncRefHolderComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_anchor)
		ZEN_REFLECT_FIELD(_light)
	ZEN_END_REFLECT(SyncRefHolderComponent)

	/** ZTFS v2 の最小ライター(C# StructValueTaggedCodec と同じ wire。float と参照だけ)。 */
	class ZtfsDoc final
	{
	public:
		ZtfsDoc()
		{
			const uint8_t header[]{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
			_bytes.insert(_bytes.end(), std::begin(header), std::end(header));
		}

		ZtfsDoc& Float(const char* name, const float value)
		{
			Name(name);
			_bytes.push_back(4); // wire Fixed32
			_bytes.push_back(4); // length
			const auto* bytes{ reinterpret_cast<const uint8_t*>(&value) };
			_bytes.insert(_bytes.end(), bytes, bytes + sizeof(value));
			return *this;
		}

		ZtfsDoc& Utf8(const char* name, const char* text)
		{
			Name(name);
			_bytes.push_back(6); // wire String
			const size_t len{ std::strlen(text) };
			_bytes.push_back(static_cast<uint8_t>(len));
			_bytes.insert(_bytes.end(), text, text + len);
			return *this;
		}

		ZtfsDoc& ObjectRef(const char* name, const uint64_t entityId, const uint64_t componentId)
		{
			Name(name);
			_bytes.push_back(16); // wire ObjectRef
			_bytes.push_back(16); // length
			const uint64_t ids[2]{ entityId, componentId };
			const auto* bytes{ reinterpret_cast<const uint8_t*>(ids) };
			_bytes.insert(_bytes.end(), bytes, bytes + sizeof(ids));
			return *this;
		}

		[[nodiscard]] Span<const std::byte> Bytes() const noexcept
		{
			return Span<const std::byte>{ reinterpret_cast<const std::byte*>(_bytes.data()), _bytes.size() };
		}

	private:
		void Name(const char* name)
		{
			const size_t length{ std::strlen(name) };
			_bytes.push_back(static_cast<uint8_t>(length));
			_bytes.insert(_bytes.end(), name, name + length);
		}

		std::vector<uint8_t> _bytes{};
	};

	/** どのアンカーで何回呼ばれたか、バッチが括られたかを記録する sink。 */
	class RecordingSink final : public ScriptComponentSink
	{
	public:
		explicit RecordingSink(World& world) : ScriptComponentSink{ world } {}

		[[nodiscard]] bool IsScriptType(StringView typeName) const override { return typeName == StringView{ u8"Game.Probe" }; }
		// 組み立て経路は直接 attach を使わない(値はアンカーが運び、World の通知で届く)。
		void OnScriptAttached(EntityHandle, StringView, Span<const std::byte>, ComponentHandle) override { ++directAttached; }
		void OnScriptDetached(EntityHandle, StringView, ComponentHandle) override {}

		// managed へ届く通知(ScriptHost の DeliverScript / バッチと同じ受け口)。
		void OnComponentAdded(EntityHandle, Entity&, EntityComponent& component) override
		{
			if (const ScriptComponent* anchor{ Cast<ScriptComponent>(&component) })
			{
				Record(*anchor);
			}
		}
		void OnScriptValuesChanged(EntityHandle, Entity&, ScriptComponent& anchor) override { Record(anchor); }
		void OnAttachBatchBegin() override { ++batchDepth; ++batchBegins; }
		void OnAttachBatchEnd() override { --batchDepth; ++batchEnds; }

		void Record(const ScriptComponent& anchor)
		{
			attachedAnchors.push_back(anchor.GetComponentHandle());
			lastFieldsSize = anchor.GetFields().size();
			attachedInsideBatch = attachedInsideBatch || batchDepth > 0;
		}

		int directAttached{ 0 };

		std::vector<ComponentHandle> attachedAnchors{};
		size_t lastFieldsSize{ 0 };
		int batchDepth{ 0 };
		int batchBegins{ 0 };
		int batchEnds{ 0 };
		bool attachedInsideBatch{ false };
	};

	struct Fixture final
	{
		World world{};
		ResourceManager resources{};
		RecordingSink* sink{ nullptr };
		std::unique_ptr<SceneSyncWorldApplier> applier{};

		explicit Fixture(const bool withSink = false)
		{
			if (withSink)
			{
				sink = new RecordingSink{ world };
				world.Subsystems().RegisterInstance<ScriptComponentSink>(std::unique_ptr<ScriptComponentSink>{ sink });
				EXPECT_TRUE(world.Subsystems().Initialize());
				world.AddObserver(*sink); // 実物(ScriptHost の sink)と同じく World を購読する
			}
			applier = std::make_unique<SceneSyncWorldApplier>(world, resources, nullptr);
		}
		~Fixture()
		{
			applier.reset();
			if (sink != nullptr)
			{
				EXPECT_EQ(sink->directAttached, 0); // 組み立て経路は直接 attach を使わない
				world.RemoveObserver(*sink);
			}
			world.Subsystems().Deinitialize();
		}

		[[nodiscard]] Entity* Native(const uint64_t editorId)
		{
			return world.GetEntity(EntityHandle{ applier->ToNativeRaw(editorId) });
		}

		[[nodiscard]] std::vector<float> Intensities(const uint64_t editorId)
		{
			std::vector<float> values{};
			if (Entity* entity{ Native(editorId) })
			{
				entity->ForEachComponent([&](EntityComponent& component)
					{
						if (const PointLightComponent* light{ Cast<PointLightComponent>(&component) })
						{
							values.push_back(light->GetIntensity());
						}
					});
			}
			return values;
		}

		template <typename T>
		[[nodiscard]] int CountOf(const uint64_t editorId)
		{
			int count{ 0 };
			if (Entity* entity{ Native(editorId) })
			{
				entity->ForEachComponent([&](EntityComponent& component) { count += Cast<T>(&component) != nullptr ? 1 : 0; });
			}
			return count;
		}
	};
}

// エディタから届く String 欄(衝突プリセット名)が部品へ写る(#54 の根本原因 = ランタイム側が String を捨てていた)。
TEST(SceneSyncWorldApplierTest, AttachComponentAppliesStringFields)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "shard");
	f.applier->AttachComponent(1, "BoxColliderComponent", ZtfsDoc{}.Utf8("_collisionPreset", "OverlapAll").Bytes(), 30);
	Entity* const entity{ f.Native(1) };
	ASSERT_NE(entity, nullptr);
	const BoxColliderComponent* const collider{ entity->FindComponentByType<BoxColliderComponent>() };
	ASSERT_NE(collider, nullptr);
	EXPECT_TRUE(collider->GetCollisionPreset().Equals(StringView{ u8"OverlapAll" }));
	// 同じ個体の更新で空に戻せる。
	f.applier->AttachComponent(1, "BoxColliderComponent", ZtfsDoc{}.Utf8("_collisionPreset", "").Bytes(), 30);
	EXPECT_TRUE(collider->GetCollisionPreset().IsEmpty());
}

TEST(SceneSyncWorldApplierTest, ComponentIdIdentifiesTheIndividual_CreateUpdateDelete)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "lamp");

	// 初めて見る id = 新しい個体。同じ型が既に付いていても足す(同じ Entity に同型を複数持てる)。
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes(), 10);
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 2.0f).Bytes(), 11);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 1.0f, 2.0f }));

	// 既知の id = その個体の更新(増えない。もう片方は触らない)。
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 5.0f).Bytes(), 11);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 1.0f, 5.0f }));

	// Detach はその個体だけ。型が同じ別の個体は残る。
	f.applier->DetachComponent(1, "PointLightComponent", 10);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 5.0f }));

	// もう居ない id / 届いていない id = 何もしない(型で代わりを探して別の個体を消さない)。
	f.applier->DetachComponent(1, "PointLightComponent", 10);
	f.applier->DetachComponent(1, "PointLightComponent", 99);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 5.0f }));

	// 外した個体と同じ id が再び届く(削除の Undo)= 新しい個体として戻る。
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes(), 10);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 5.0f, 1.0f }));
}

TEST(SceneSyncWorldApplierTest, SameIdOnAnotherEntityOrAnotherType_IsANewIndividual)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "a");
	f.applier->Spawn(2, 0, 1, "b");
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes(), 10);

	// 同じ id が別の Entity 宛に届いた: 元の Entity の個体を書き換えない(その Entity に付いたままの個体だけが「同じ個体」)。
	f.applier->AttachComponent(2, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 9.0f).Bytes(), 10);
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 1.0f }));
	EXPECT_EQ(f.Intensities(2), (std::vector<float>{ 9.0f }));
}

TEST(SceneSyncWorldApplierTest, SendersWithoutComponentId_KeepTypeKeyedUpsert)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "lamp");
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes());
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 2.0f).Bytes());
	EXPECT_EQ(f.Intensities(1), (std::vector<float>{ 2.0f })); // 型で upsert(id を持たない旧送信側の互換)

	f.applier->DetachComponent(1, "PointLightComponent");
	EXPECT_TRUE(f.Intensities(1).empty());
}

TEST(SceneSyncWorldApplierTest, DisallowMultipleTypes_AreMergedIntoTheExistingIndividual)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "e");
	f.applier->AttachComponent(1, "TransformComponent", ZtfsDoc{}.Bytes(), 1);
	f.applier->AttachComponent(1, "TransformComponent", ZtfsDoc{}.Bytes(), 2); // ZNCLASS(DisallowMultiple) = 2 個目は作らない
	EXPECT_EQ(f.CountOf<TransformComponent>(1), 1);
}

TEST(SceneSyncWorldApplierTest, ObjectReferences_ResolveToTheReferencedIndividual_AfterResend)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "switch");
	// 参照先(Entity 2 / その 2 個目のライト = id 11)はまだ届いていない → 無効のまま。
	const ZtfsDoc holderDoc{ ZtfsDoc{}.ObjectRef("_anchor", 2, 0).ObjectRef("_light", 2, 11) };
	f.applier->AttachComponent(1, "SyncRefHolderComponent", holderDoc.Bytes(), 20);
	SyncRefHolderComponent* holder{ f.Native(1)->FindComponentByType<SyncRefHolderComponent>() };
	ASSERT_NE(holder, nullptr);
	EXPECT_EQ(holder->_anchor, EntityHandle{});
	EXPECT_FALSE(holder->_light.IsValid());

	f.applier->Spawn(2, 0, 1, "lamp");
	f.applier->AttachComponent(2, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes(), 10);
	f.applier->AttachComponent(2, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 2.0f).Bytes(), 11);

	// エディタは相手を送った後に参照元を送り直す(同じ id = 同じ個体の更新。増えない)。
	f.applier->AttachComponent(1, "SyncRefHolderComponent", holderDoc.Bytes(), 20);
	EXPECT_EQ(f.CountOf<SyncRefHolderComponent>(1), 1);
	EXPECT_EQ(f.Native(1)->FindComponentByType<SyncRefHolderComponent>(), holder);
	EXPECT_EQ(static_cast<uint64_t>(holder->_anchor), f.applier->ToNativeRaw(2));
	const PointLightComponent* light{ holder->_light.Resolve(f.world) };
	ASSERT_NE(light, nullptr);
	EXPECT_FLOAT_EQ(light->GetIntensity(), 2.0f); // 同型 2 個のうち、指した方(2 個目)

	// 参照先の個体が外れたら、ハンドルは失効する(もう片方へすり替わらない)。
	f.applier->DetachComponent(2, "PointLightComponent", 11);
	EXPECT_EQ(holder->_light.Resolve(f.world), nullptr);
}

TEST(SceneSyncWorldApplierTest, Scripts_AreIndividualsToo_AndSnapshotsAreBatched)
{
	Fixture f{ /*withSink*/ true };

	// スナップショット(BeginLoad〜EndLoad)はスクリプトの attach バッチで括られる
	// (ライフサイクルは全個体が届いてから = 初期化コードに途中の状態を見せない)。
	f.applier->BeginLoad();
	EXPECT_EQ(f.sink->batchBegins, 1);
	f.applier->Spawn(1, 0, 0, "e");
	f.applier->AttachComponent(1, "Game.Probe", ZtfsDoc{}.Bytes(), 30);
	f.applier->AttachComponent(1, "Game.Probe", ZtfsDoc{}.Bytes(), 31); // 同じスクリプト型の 2 個目
	f.applier->EndLoad();
	EXPECT_EQ(f.sink->batchEnds, 1);
	EXPECT_EQ(f.sink->batchDepth, 0);
	EXPECT_TRUE(f.sink->attachedInsideBatch);

	EXPECT_EQ(f.CountOf<ScriptComponent>(1), 2);
	// 個体ごとに「作る(追加の通知。値は空)→ 値を読む(値の通知)」の 2 回(cooked の実体化・World の複製と同じ順。
	// ライフサイクルはバッチの終わりまで止まるので、初期化コードは値の入った状態しか見ない)。
	ASSERT_EQ(f.sink->attachedAnchors.size(), 4u);
	const ComponentHandle first{ f.sink->attachedAnchors[0] };
	const ComponentHandle second{ f.sink->attachedAnchors[2] };
	EXPECT_EQ(f.sink->attachedAnchors[1], first);
	EXPECT_EQ(f.sink->attachedAnchors[3], second);
	EXPECT_TRUE(first.IsValid());
	EXPECT_NE(first, second); // 個体 = アンカー。sink まで個体の指定が届く

	// 値の再送は個体を名指す(アンカーは増えない)。
	f.applier->AttachComponent(1, "Game.Probe", ZtfsDoc{}.Float("Speed", 3.0f).Bytes(), 30);
	EXPECT_EQ(f.CountOf<ScriptComponent>(1), 2);
	EXPECT_EQ(f.sink->attachedAnchors.back(), first);
	EXPECT_GT(f.sink->lastFieldsSize, 6u);

	f.applier->DetachComponent(1, "Game.Probe", 31);
	EXPECT_EQ(f.CountOf<ScriptComponent>(1), 1);
	EXPECT_EQ(second.Resolve(f.world), nullptr);
	EXPECT_NE(first.Resolve(f.world), nullptr);

	// 次のスナップショットで対応表は畳まれる(前のレベルの id が残らない)。
	f.applier->BeginLoad();
	EXPECT_EQ(f.applier->ToNativeRaw(1), 0u);
	f.applier->EndLoad();
	EXPECT_EQ(f.sink->batchBegins, 2);
	EXPECT_EQ(f.sink->batchEnds, 2);
}

TEST(SceneSyncWorldApplierTest, EntityLifecycle_MapsEditorIdsBothWays)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "parent");
	f.applier->Spawn(2, 1, 0, "child");
	const uint64_t parentRaw{ f.applier->ToNativeRaw(1) };
	const uint64_t childRaw{ f.applier->ToNativeRaw(2) };
	ASSERT_NE(parentRaw, 0u);
	ASSERT_NE(childRaw, 0u);
	EXPECT_EQ(f.applier->ToEditorId(childRaw), 2u);
	ASSERT_EQ(f.Native(1)->GetChildren().size(), 1u);
	EXPECT_EQ(static_cast<uint64_t>(f.Native(1)->GetChildren()[0]), childRaw);

	// 親を消すと部分木ごと対応表から外れる(消えた個体宛のメッセージは何もしない)。
	f.applier->Destroy(1);
	EXPECT_EQ(f.applier->ToNativeRaw(1), 0u);
	EXPECT_EQ(f.applier->ToNativeRaw(2), 0u);
	EXPECT_EQ(f.applier->ToEditorId(childRaw), 0u);
	f.applier->AttachComponent(2, "PointLightComponent", ZtfsDoc{}.Bytes(), 10); // 落ちない・何も作らない
	EXPECT_EQ(f.world.GetEntity(EntityHandle{ childRaw }), nullptr);
}

// ビューポートでの編集(スプラインのハンドル等)の書き戻し先: 実行時の個体 → エディタのコンポーネント id。
TEST(SceneSyncWorldApplierTest, ComponentHandles_MapBackToEditorComponentIds)
{
	Fixture f{};
	f.applier->Spawn(1, 0, 0, "lamps");
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 1.0f).Bytes(), 10);
	f.applier->AttachComponent(1, "PointLightComponent", ZtfsDoc{}.Float("_intensity", 2.0f).Bytes(), 11);

	std::vector<ComponentHandle> lights{};
	f.Native(1)->ForEachComponent([&lights](EntityComponent& component)
	{
		if (Cast<PointLightComponent>(&component) != nullptr)
		{
			lights.push_back(component.GetComponentHandle());
		}
	});
	ASSERT_EQ(lights.size(), 2u);
	EXPECT_EQ(f.applier->ToEditorComponentId(lights[0]), 10u);
	EXPECT_EQ(f.applier->ToEditorComponentId(lights[1]), 11u); // 同型でも個体ごと
	EXPECT_EQ(f.applier->ToEditorComponentId(ComponentHandle{}), 0u);

	// 外した個体はもう引けない(serial は再利用されない)。
	f.applier->DetachComponent(1, "PointLightComponent", 10);
	EXPECT_EQ(f.applier->ToEditorComponentId(lights[0]), 0u);
	EXPECT_EQ(f.applier->ToEditorComponentId(lights[1]), 11u);
}
