#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstddef>
#include <memory>
#include <string>

// CoreCLR ホスト(ScriptHost)の実ランタイム検証。ZenManaged.dll(<binaries>/managed)が必要で、
// 未ビルド環境では SKIP する(dotnet build Engine/Sources/Managed/ZenManaged)。
// スクリプトは ZenManaged 組み込みの SelfTest スクリプト(+X へ Speed*dt 移動)を使い、
// attach → Update ディスパッチ → transform 書き戻し → detach の一巡を C++ 側から観測する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kSelfTestType[]{ u8"ZenManaged.SelfTest.SelfTestScript" };

		// StructValueTaggedCodec(C#)が書く ZTBS document と同一バイト列: { Speed: Single 2.0f }。
		// [magic 'ZTBS'][ver 2][names=1]["Speed"][fields=1][nameIndex 0][len 5][kind Single][2.0f]
		constexpr uint8_t kSpeedTwoBlob[]{
			0x5A, 0x54, 0x42, 0x53, // 'ZTBS' (LE u32 0x5342545A)
			0x02, 0x00,             // version 2
			0x01,                   // name count
			0x05, 'S', 'p', 'e', 'e', 'd',
			0x01,                   // field count
			0x00,                   // name index
			0x05,                   // value length
			0x04,                   // Kind.Single
			0x00, 0x00, 0x00, 0x40, // 2.0f
		};

		class ScriptHostTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(ScriptHostDesc{}))
				{
					_host.reset();
					GTEST_SKIP() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
				}
				_sink = _host->CreateSink();
			}

			void TearDown() override
			{
				_sink.reset();
				if (_host)
				{
					_host->Shutdown();
					_host.reset();
				}
			}

			/** TransformComponent 付きエンティティを作る。 */
			[[nodiscard]] EntityId CreateTransformEntity()
			{
				const EntityId id{ _world.CreateEntity("script-test") };
				_world.GetEntity(id)->AddComponent(new TransformComponent());
				return id;
			}

			void TickUpdate(float deltaSeconds)
			{
				_scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = ++_frame });
			}

			[[nodiscard]] float TranslationX(EntityId id)
			{
				return _world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(ScriptHostTest, BuiltinScriptTypeIsRecognized)
	{
		EXPECT_TRUE(_sink->IsScriptType(StringView{ kSelfTestType }));
		EXPECT_FALSE(_sink->IsScriptType(StringView{ u8"Game.NoSuchScript" }));
	}

	TEST_F(ScriptHostTest, AttachUpdateMovesEntityAndDetachStops)
	{
		const EntityId id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType }, {}); // 既定 Speed=1

		TickUpdate(0.5f);
		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // 1.0 * (0.5+0.5)

		_sink->OnScriptDetached(id, StringView{ kSelfTestType });
		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // detach 後は動かない
	}

	TEST_F(ScriptHostTest, ZtbsBlobAppliesProperties)
	{
		const EntityId id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(kSpeedTwoBlob), sizeof(kSpeedTwoBlob) });

		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // Speed=2.0 * 0.5

		// upsert 再送(プロパティ編集の経路): 同じ (entity, type) へ blob 再適用。インスタンスは増えない。
		_sink->OnScriptAttached(id, StringView{ kSelfTestType },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(kSpeedTwoBlob), sizeof(kSpeedTwoBlob) });
		TickUpdate(0.25f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.5f); // +2.0*0.25(二重 attach なら +1.0 になる)
	}

	TEST_F(ScriptHostTest, EntityDestroyedDetachesScripts)
	{
		const EntityId id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType }, {});
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f);

		// 直接 DestroyEntity するだけで WorldObserver(sink)が managed を追従させる(手動通知なし)。
		_world.DestroyEntity(id);
		TickUpdate(1.0f); // detach 済み=Update は呼ばれない(残っていれば GetLocalTransform false の空回り)
	}

	TEST_F(ScriptHostTest, WorldObserverDrivesAnchorAttachAndDetach)
	{
		// sink の script API を一切直接呼ばず、ScriptComponent アンカーの直接 Add/Destroy(SceneSync を
		// 経ないゲームコード相当)だけで managed インスタンスが生成・破棄されることを確認する。
		const EntityId id{ CreateTransformEntity() };
		auto* anchor{ new ScriptComponent() };
		anchor->SetScriptType(std::u8string{ kSelfTestType });
		_world.GetEntity(id)->AddComponent(anchor); // → OnComponentAdded → managed attach(既定 Speed=1)

		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f);

		_world.GetEntity(id)->DestroyComponent(anchor->GetComponentID()); // → OnComponentRemoving → managed detach
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // 止まっている(通知が漏れていれば動き続ける)
	}
}
