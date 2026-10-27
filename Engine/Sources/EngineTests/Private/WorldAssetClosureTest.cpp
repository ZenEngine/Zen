#include <ZnEngine/Entity/WorldAssetClosure.h>

#include <ZnAsset/FieldTaggedWriter.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZenTesting/TempDirectory.h>

#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

// Play 前に揃える資産の閉包(Docs/Design/PlayPathUnificationPlan.md D2)。
// - World の全コンポーネントの資産参照を集める(単独・配列の要素・入れ子の struct・スクリプトの値の中の AssetRef)
// - 揃い具合: Ready / 未着(読み込み中・場所の未着)/ 読めなかった の振り分け
using namespace zen;

namespace
{
	struct ClosureProbeInner
	{
		ZEN_REFLECT_BODY_VALUE()

		TResourcePtr<ResPrefab> nested{};
	};

	/** 資産参照をいろいろな形で持つ probe(手書き reflection)。 */
	class ClosureProbeComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		TResourcePtr<ResPrefab> single{};
		std::vector<TResourcePtr<ResPrefab>> list{};
		ClosureProbeInner inner{};
		std::vector<ClosureProbeInner> inners{};
	};

	ZEN_BEGIN_REFLECT(ClosureProbeInner)
		ZEN_REFLECT_FIELD(nested)
	ZEN_END_REFLECT(ClosureProbeInner)

	ZEN_BEGIN_REFLECT_CLASS(ClosureProbeComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(single)
		ZEN_REFLECT_FIELD(list)
		ZEN_REFLECT_FIELD(inner)
		ZEN_REFLECT_FIELD(inners)
	ZEN_END_REFLECT(ClosureProbeComponent)

	[[nodiscard]] Guid MakeGuid(const uint64_t n) { return Guid{ n, 0xC105u }; }

	[[nodiscard]] bool Contains(const std::vector<ResourceId>& ids, const Guid& id)
	{
		return std::find_if(ids.begin(), ids.end(), [&](const ResourceId& r) { return r.value == id; }) != ids.end();
	}

	/** スクリプトの値(ZTFS v2): { "Target": AssetRef, "Items": [AssetRef, Null], "Inner": { "Mesh": AssetRef } }。 */
	[[nodiscard]] std::vector<std::byte> ScriptDocument(const Guid& a, const Guid& b, const Guid& c)
	{
		const auto assetRef = [](const Guid& id)
		{
			FieldTaggedWriter value{};
			value.WriteUInt64(id.low);
			value.WriteUInt64(id.high);
			return value;
		};
		FieldTaggedWriter inner{};
		{
			const FieldTaggedWriter mesh{ assetRef(c) };
			inner.WriteField(u8"Mesh", FieldWire::AssetRef, mesh.Bytes());
		}
		FieldTaggedWriter items{};
		items.WriteArrayCount(2);
		{
			const FieldTaggedWriter first{ assetRef(b) };
			items.WriteArrayItem(FieldWire::AssetRef, first.Bytes());
			items.WriteArrayItem(FieldWire::Null, Span<const std::byte>{});
		}
		FieldTaggedWriter out{};
		out.WriteHeader();
		out.WriteField(u8"Inner", FieldWire::Struct, inner.Bytes());
		out.WriteField(u8"Items", FieldWire::Array, items.Bytes());
		{
			const FieldTaggedWriter target{ assetRef(a) };
			out.WriteField(u8"Target", FieldWire::AssetRef, target.Bytes());
		}
		return out.TakeBytes();
	}
}

TEST(WorldAssetClosureTest, CollectsNativeAndScriptAssetReferencesWithoutDuplicates)
{
	World world{};
	const EntityHandle id{ world.CreateEntity("e") };
	Entity* entity{ world.GetEntity(id) };
	auto* probe{ new ClosureProbeComponent() };
	probe->single = TResourcePtr<ResPrefab>{ MakeGuid(1) };
	probe->list = { TResourcePtr<ResPrefab>{ MakeGuid(2) }, TResourcePtr<ResPrefab>{}, TResourcePtr<ResPrefab>{ MakeGuid(1) } };
	probe->inner.nested = TResourcePtr<ResPrefab>{ MakeGuid(3) };
	probe->inners.resize(1);
	probe->inners[0].nested = TResourcePtr<ResPrefab>{ MakeGuid(4) };
	entity->AddComponent(probe);

	auto* script{ new ScriptComponent() };
	script->SetScriptType(u8"Game.Probe");
	const std::vector<std::byte> document{ ScriptDocument(MakeGuid(5), MakeGuid(6), MakeGuid(2)) };
	script->SetFields(Span<const std::byte>{ document.data(), document.size() });
	entity->AddComponent(script);

	std::vector<ResourceId> roots{};
	CollectWorldAssetRoots(world, roots);
	EXPECT_EQ(roots.size(), 6u) << "1..6 を 1 回ずつ(無効な参照・重複は入らない)";
	for (uint64_t n{ 1 }; n <= 6; ++n)
	{
		EXPECT_TRUE(Contains(roots, MakeGuid(n))) << n;
	}
}

TEST(WorldAssetClosureTest, ClassifiesReadyPendingAndFailed)
{
	ResourceManager resources{};
	// Ready: 手続き資産(正本が既にある)。
	ResPrefab readyPrefab{};
	const std::byte cooked[4]{};
	readyPrefab.SetCookedEntities(Span<const std::byte>{ cooked, sizeof(cooked) });
	const TResourcePtr<ResPrefab> ready{ resources.AddProcedural(std::move(readyPrefab)) };
	ASSERT_TRUE(ready);
	const ResourceId readyId{ ready->SourceGuid() };
	// 場所が未登録(エディタ接続中なら cook-on-resolve の RegisterAssetPath を待つ)。
	const ResourceId unregistered{ MakeGuid(100) };
	// 場所はあるが読めない(ファイルが無い = 待っても来ない)。
	const zen::test::TempDirectory scratch{ "ZenWorldAssetClosureTest" };
	const std::u8string missing{ (scratch / "missing.znasset").u8string() };
	const ResourceId broken{ MakeGuid(101) };
	resources.RegisterAssetPath(broken, missing);

	const std::vector<ResourceId> roots{ readyId, unregistered, broken };
	const Span<const ResourceId> span{ roots.data(), roots.size() };

	// 要求した直後: 読み込みはまだ終わっていない(場所のあるものはキューに乗る)。
	const WorldAssetReadiness first{ EvaluateAssetReadiness(resources, span, true, true) };
	EXPECT_EQ(first.total, 3u);
	EXPECT_EQ(first.ready, 1u);
	EXPECT_FALSE(first.IsSettled());

	// 読み込みを終端まで進める(ResourceLoadRequest::Wait がゲームスレッドのポンプを回す)。
	const ResourceLoadRequestPtr request{ resources.Load(span) };
	ASSERT_NE(request, nullptr);
	request->Wait();

	// エディタ接続中: 場所の未着は「まだ着いていない」、場所があって読めないものは「読めなかった」。
	const WorldAssetReadiness connected{ EvaluateAssetReadiness(resources, span, false, true) };
	EXPECT_EQ(connected.ready, 1u);
	ASSERT_EQ(connected.pending.size(), 1u);
	EXPECT_EQ(connected.pending[0], unregistered);
	ASSERT_EQ(connected.failed.size(), 1u);
	EXPECT_EQ(connected.failed[0], broken);
	EXPECT_FALSE(connected.IsSettled());

	// スタンドアロン: 場所は後から来ない = どちらも「読めなかった」で、待つ物は無い。
	const WorldAssetReadiness standalone{ EvaluateAssetReadiness(resources, span, false, false) };
	EXPECT_TRUE(standalone.IsSettled());
	EXPECT_EQ(standalone.failed.size(), 2u);

	// 理由の文は登録済みならパス、未登録なら Guid。
	const String described{ DescribeAssets(resources, span, 8) };
	const std::u8string_view text{ described.GetData(), described.Len() };
	EXPECT_NE(text.find(std::u8string_view{ missing }), std::u8string_view::npos);
	EXPECT_NE(text.find(u8"場所が未登録"), std::u8string_view::npos);
}
