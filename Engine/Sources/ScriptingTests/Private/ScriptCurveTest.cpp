#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<CurveProduct>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// C# のカーブ資産 hard 参照(`[ZnProperty] public ResCurveFloat Curve;`)を実 CoreCLR 経由で検証する:
// - 値の適用で hard 参照が集められ、アンカー(ScriptComponent)に自動ロード + ピンが付く(配列の中も含む)
// - Curve.TryEvaluate が native の評価器を通る(C# 側に第 2 の評価器は無い)
// - 同じ guid の資産を差し替える(= 再ロード)と、次のフレームから新しい形で評価される(ライブ反映)
// - 未登録の guid は false(読み込み要求だけ出る)
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.CurveProbeScript" };
		constexpr Guid kCurveGuid{ 0xC0FFEE, 0x1 };
		constexpr Guid kExtraGuid{ 0xC0FFEE, 0x2 };

		/** ZTFS v2 document(テスト用最小実装。ScriptPropertyTest と同じビット規約)。 */
		struct Ztfs final
		{
			static void Varint(std::vector<uint8_t>& bytes, uint64_t value)
			{
				while (value >= 0x80)
				{
					bytes.push_back(static_cast<uint8_t>(value | 0x80));
					value >>= 7;
				}
				bytes.push_back(static_cast<uint8_t>(value));
			}

			[[nodiscard]] static std::vector<uint8_t> AssetRef(const Guid& guid)
			{
				std::vector<uint8_t> v(16);
				const uint64_t low{ guid.low };
				const uint64_t high{ guid.high };
				std::memcpy(v.data(), &low, 8);
				std::memcpy(v.data() + 8, &high, 8);
				return v;
			}

			static void Field(std::vector<uint8_t>& doc, const std::string& name, uint8_t wire, const std::vector<uint8_t>& payload)
			{
				Varint(doc, name.size());
				doc.insert(doc.end(), name.begin(), name.end());
				doc.push_back(wire);
				Varint(doc, payload.size());
				doc.insert(doc.end(), payload.begin(), payload.end());
			}
		};

		[[nodiscard]] std::vector<uint8_t> BuildProbeBlob(const Guid& curve)
		{
			std::vector<uint8_t> doc{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
			Ztfs::Field(doc, "Curve", 10, Ztfs::AssetRef(curve));        // AssetRef
			std::vector<uint8_t> array{};
			Ztfs::Varint(array, 2);
			for (const Guid& g : { kExtraGuid, Guid{} })
			{
				const std::vector<uint8_t> element{ Ztfs::AssetRef(g) };
				array.push_back(10);
				Ztfs::Varint(array, element.size());
				array.insert(array.end(), element.begin(), element.end());
			}
			Ztfs::Field(doc, "Extra", 8, array); // Array
			return doc;
		}

		/** 0 秒で 0、1 秒で endValue の直線(1000/1)。0.5 秒の値 = endValue / 2。 */
		[[nodiscard]] ResCurveFloat MakeLinearCurve(float endValue)
		{
			CurveProductKey keys[2]{};
			keys[0].tick = 0;
			keys[0].value = 0.0f;
			keys[0].interp = 1;
			keys[1].tick = 1000;
			keys[1].value = endValue;
			keys[1].interp = 1;
			CurveProductChannel channel{};
			channel.keyStart = 0;
			channel.keyCount = 2;
			ProductBlobBuilder<CurveProduct> builder{};
			builder.Root().rateNumerator = 1000;
			builder.Root().rateDenominator = 1;
			builder.Root().channels = builder.Append(Span<const CurveProductChannel>{ &channel, 1 });
			builder.Root().keys = builder.Append(Span<const CurveProductKey>{ keys, 2 });
			const std::vector<std::byte> bytes{ builder.Finish() };
			ResCurveFloat curve{};
			EXPECT_TRUE(curve.LoadFromBlob(ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() })));
			curve.SetSourceGuid(kCurveGuid);
			return curve;
		}

		[[nodiscard]] float ProbeX(World& world, EntityHandle id)
		{
			return world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
		}
	}

	TEST(ScriptCurveTest, HardRefPinsAndEvaluatesAndFollowsReload)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		ResourceManager resources{};
		host.SetResourceManager(resources);
		(void)resources.AddProcedural<ResCurveFloat>(MakeLinearCurve(8.0f)); // 行は Ready

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle id{ world.CreateEntity("curve-probe") };
			Entity* entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent());
			auto* anchor{ new ScriptComponent() };
			anchor->SetScriptType(std::u8string{ kProbeType });
			entity->AddComponent(anchor);

			const std::vector<uint8_t> blob{ BuildProbeBlob(kCurveGuid) };
			sink->OnScriptAttached(id, StringView{ kProbeType },
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(blob.data()), blob.size() }, anchor->GetComponentHandle());

			// 値の適用で hard 参照(Curve と Extra の有効な 1 要素)がアンカーにピンされる。
			ASSERT_NE(anchor->GetHardResourcePins(), nullptr);
			EXPECT_EQ(anchor->GetHardResourcePins()->TotalCount(), 2u);

			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
			EXPECT_FLOAT_EQ(ProbeX(world, id), 4.0f); // native の評価器 = 8 * 0.5
			EXPECT_FLOAT_EQ(world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY(), 1.0f);

			// 同じ guid の資産を差し替える(再ロードに相当)→ 次のフレームから新しい形。
			(void)resources.AddProcedural<ResCurveFloat>(MakeLinearCurve(2.0f));
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 2 });
			EXPECT_FLOAT_EQ(ProbeX(world, id), 1.0f);

			// 未登録の guid: 評価できない(-1)。
			const std::vector<uint8_t> missing{ BuildProbeBlob(Guid{ 0xDEAD, 0xBEEF }) };
			sink->OnScriptAttached(id, StringView{ kProbeType },
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(missing.data()), missing.size() }, anchor->GetComponentHandle());
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 3 });
			EXPECT_FLOAT_EQ(ProbeX(world, id), -1.0f);
		}
		host.Shutdown();
	}
}
