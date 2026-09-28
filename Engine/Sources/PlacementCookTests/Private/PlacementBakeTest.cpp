#include "TestWorld.h"
#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementGeometry.h>
#include <ZnPlacementCook/PlacementProduct.h>
#include <ZnPlacementCook/PlacementOverrides.h>
#include <ZnPlacementCook/PlacementCook.products.generated.h> // ProductTraits(ProductView::Open)
#include <cmath>
#include <cstring>
#include <optional>
#include <set>
#include <gtest/gtest.h>

// 焼き(§6.3)。候補 → 交差判定 → 子 → 予算 → 台帳、相 A/B のはみ出し規則、product 書き出し。
namespace
{
	using namespace zen;
	using namespace zen::test;

	[[nodiscard]] size_t CountAll(const PlacementBakeResult& r)
	{
		size_t n{ 0 };
		for (const PlacedSectorResult& s : r.sectors) n += s.instances.size();
		return n;
	}
}

TEST(PlacementBake, FlatTerrainPlacesTreesWithoutOverlapOrSteepSlopes)
{
	TestWorld world{};
	// x ∈ (250, 300) は 56° の斜面(heightScale 100 の範囲内。300 以降は clamp で平ら)。
	world.Build(3, 2, [](float x, float z) { return 20.0f + 3.0f * std::sin(x * 0.05f) * std::cos(z * 0.04f) + (x > 250.0f ? std::fmin(x - 250.0f, 50.0f) * 1.5f : 0.0f); });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 6.0f) };
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 7;
	const PlacementBakeResult r{ BakePlacementFull(input) };
	ASSERT_EQ(r.sectors.size(), 6u);
	EXPECT_GT(CountAll(r), 40u);
	std::set<uint64_t> ids{};
	for (const PlacedSectorResult& s : r.sectors)
	{
		for (size_t i = 0; i < s.instances.size(); ++i)
		{
			const PlacedInstanceResult& a{ s.instances[i] };
			ASSERT_TRUE(ids.insert(a.candidateId).second);
			EXPECT_EQ(a.layerIndex, 0u);
			EXPECT_EQ(a.depth, 0u);
			// 接地: 高さ場と一致
			Fixed y{};
			ASSERT_TRUE(PlacementSampleHeight(world.view, a.x, a.z, y));
			EXPECT_EQ(a.y, y);
			// 傾斜制限は viability(35° + 5° の落ち)で効く: 斜面の中(56°)には置かれない
			EXPECT_TRUE(FF(a.x) < 253.0f || FF(a.x) > 297.0f) << FF(a.x);
			// セクタ内(はみ出し ≤ 2 m)
			EXPECT_GE(FF(a.x), static_cast<float>(s.sectorX) * 128.0f - 2.5f);
			EXPECT_LT(FF(a.x), static_cast<float>(s.sectorX + 1) * 128.0f + 2.5f);
			for (size_t j = i + 1; j < s.instances.size(); ++j)
			{
				const PlacedInstanceResult& b{ s.instances[j] };
				const float dx{ FF(a.x - b.x) }, dz{ FF(a.z - b.z) };
				const float minDist{ 2.0f * FF(a.scale) + 2.0f * FF(b.scale) };
				EXPECT_GT(std::sqrt(dx * dx + dz * dz), minDist - 1e-3f);
			}
			// 相 B は隣の相 A とも重ならない
			if (!IsPlacementSectorPhaseA(s.sectorX, s.sectorZ))
			{
				EXPECT_EQ(a.flags & kPlacedFlagProtruding, 0u);
				for (int dz = -1; dz <= 1; ++dz)
					for (int dx = -1; dx <= 1; ++dx)
					{
						const PlacedSectorResult* n{ r.Sector(s.sectorX + dx, s.sectorZ + dz) };
						if (n == nullptr || (dx == 0 && dz == 0)) continue;
						for (const PlacedInstanceResult& b : n->instances)
						{
							const float ddx{ FF(a.x - b.x) }, ddz{ FF(a.z - b.z) };
							const float minDist{ 2.0f * FF(a.scale) + 2.0f * FF(b.scale) };
							EXPECT_GT(std::sqrt(ddx * ddx + ddz * ddz), minDist - 1e-3f);
						}
					}
			}
		}
	}
	// 決定性: 同じ入力で同一、レイヤー GUID 変更で別(seed はノイズ命令にだけ効く)
	const PlacementBakeResult r2{ BakePlacementFull(input) };
	EXPECT_TRUE(PlacementResultsEqual(r, r2));
	EXPECT_EQ(HashPlacementResult(r), HashPlacementResult(r2));
	layers[0].layerGuid = Guid{ 77, 78 };
	const PlacementBakeResult r3{ BakePlacementFull(input) };
	EXPECT_FALSE(PlacementResultsEqual(r, r3));
}

TEST(PlacementBake, ChildrenBudgetAndQualityFlags)
{
	TestWorld world{};
	world.Build(2, 2, [](float, float) { return 30.0f; });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f), MakeTreeLayer(2, 2.0f) };
	layers[0].children = { 1 };
	layers[0].childCount = 4;
	layers[0].childOffsetMax = F(6.0f);
	layers[0].budget.maxPerSector = 5;
	layers[0].budget.qualityTier = 2;
	layers[1].density = F(4.0f); // 子: 親あたり期待 4 本(count 4 → p = 1)
	layers[1].species[0].colliderRadius = F(0.5f);
	layers[1].species[0].colliderHalfHeight = F(0.5f);
	layers[1].exclusionGroup = 2;
	layers[1].essential = true;
	layers[1].rules.maxProtrusion = F(2.0f);
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 3;
	const PlacementBakeResult r{ BakePlacementFull(input) };
	size_t roots{ 0 }, children{ 0 };
	for (const PlacedSectorResult& s : r.sectors)
	{
		size_t sectorRoots{ 0 };
		std::set<uint64_t> rootIds{};
		for (const PlacedInstanceResult& i : s.instances)
		{
			if (i.layerIndex == 0)
			{
				++sectorRoots;
				rootIds.insert(i.candidateId);
				EXPECT_EQ(i.flags & kPlacedFlagQualityMask, 2u);
				EXPECT_EQ(i.flags & kPlacedFlagEssential, 0u);
			}
		}
		for (const PlacedInstanceResult& i : s.instances)
		{
			if (i.layerIndex == 1)
			{
				++children;
				EXPECT_EQ(i.depth, 1u);
				EXPECT_NE(i.parentId, 0u);
				EXPECT_TRUE(rootIds.count(i.parentId) == 1) << "子の親は同セクタの生き残り根";
				EXPECT_EQ(i.flags & kPlacedFlagEssential, kPlacedFlagEssential);
				EXPECT_EQ(i.flags & kPlacedFlagQualityMask, 0u);
			}
		}
		EXPECT_LE(sectorRoots, 5u);
		roots += sectorRoots;
	}
	EXPECT_EQ(roots, 5u * 4u); // 平地・密度 3 本/100m² × 16384 m² ≫ 5 → 全セクタ予算いっぱい
	EXPECT_GT(children, roots); // 親 1 に対し複数の子
}

TEST(PlacementBake, OverridesDeleteMovePin)
{
	TestWorld world{};
	world.Build(2, 1, [](float, float) { return 30.0f; });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	layers[0].budget.maxPerSector = 6;
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 11;
	const PlacementBakeResult base{ BakePlacementFull(input) };
	ASSERT_GE(base.sectors[0].instances.size(), 3u);
	const PlacedInstanceResult victim{ base.sectors[0].instances[0] };
	const PlacedInstanceResult mover{ base.sectors[0].instances[1] };
	std::vector<PlacementOverride> overrides{};
	PlacementOverride del{};
	del.op = PlacementOverrideOp::Delete;
	del.candidateId = victim.candidateId;
	overrides.push_back(del);
	PlacementOverride move{};
	move.op = PlacementOverrideOp::Move;
	move.candidateId = mover.candidateId;
	move.layerIndex = 0;
	move.speciesIndex = 0;
	move.currentSectorX = 1; // 隣セクタへ移動
	move.currentSectorZ = 0;
	move.x = F(128.0f + 64.0f);
	move.y = F(30.0f);
	move.z = F(64.0f);
	move.scale = F(1.1f);
	move.rotation = mover.rotation;
	move.seed = mover.seed;
	overrides.push_back(move);
	PlacementOverride pin{};
	pin.op = PlacementOverrideOp::Pin;
	pin.candidateId = 0xDEADBEEFull;
	pin.layerIndex = 0;
	pin.speciesIndex = 0;
	pin.currentSectorX = 0;
	pin.currentSectorZ = 0;
	pin.x = F(10.0f);
	pin.y = F(30.0f);
	pin.z = F(10.0f);
	pin.scale = kFixedOne;
	overrides.push_back(pin);
	// 台帳の往復
	const std::vector<std::byte> bytes{ WritePlacementOverrides(Span<const PlacementOverride>{ overrides.data(), overrides.size() }) };
	std::vector<PlacementOverride> read{};
	ASSERT_TRUE(ReadPlacementOverrides(Span<const std::byte>{ bytes.data(), bytes.size() }, read));
	ASSERT_EQ(read.size(), 3u);
	EXPECT_EQ(read[1].x, move.x);
	EXPECT_EQ(read[2].candidateId, pin.candidateId);
	input.overrides = Span<const PlacementOverride>{ read.data(), read.size() };
	const PlacementBakeResult r{ BakePlacementFull(input) };
	bool sawVictim{ false }, sawMoverOld{ false }, sawMoverNew{ false }, sawPin{ false };
	for (const PlacedInstanceResult& i : r.sectors[0].instances)
	{
		if (i.candidateId == victim.candidateId) sawVictim = true;
		if (i.candidateId == mover.candidateId) sawMoverOld = true;
		if (i.candidateId == pin.candidateId)
		{
			sawPin = true;
			EXPECT_EQ(i.x, pin.x);
			EXPECT_EQ(i.flags & kPlacedFlagPinned, kPlacedFlagPinned);
		}
	}
	for (const PlacedInstanceResult& i : r.sectors[1].instances)
	{
		if (i.candidateId == mover.candidateId)
		{
			sawMoverNew = true;
			EXPECT_EQ(i.x, move.x);
			EXPECT_EQ(i.scale, move.scale);
			EXPECT_EQ(i.flags & kPlacedFlagPinned, kPlacedFlagPinned);
		}
	}
	EXPECT_FALSE(sawVictim);
	EXPECT_FALSE(sawMoverOld);
	EXPECT_TRUE(sawMoverNew);
	EXPECT_TRUE(sawPin);
	// 固定個体は予算に計上される(セクタ 0 の根 ≤ 6、うち 1 は pin)
	EXPECT_LE(r.sectors[0].instances.size(), 6u);
	// 固定個体の周りには他が置かれない
	for (const PlacedInstanceResult& i : r.sectors[0].instances)
	{
		if (i.candidateId == pin.candidateId) continue;
		const float dx{ FF(i.x - pin.x) }, dz{ FF(i.z - pin.z) };
		EXPECT_GT(std::sqrt(dx * dx + dz * dz), 2.0f * FF(i.scale) + 2.0f - 1e-3f);
	}
}

TEST(PlacementBake, BiomeFilterAndSpeciesWeights)
{
	TestWorld world{};
	world.Build(2, 1, [](float, float) { return 30.0f; });
	world.SetBiome([](float x, float) { return x < 128.0f ? 1 : 2; });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	layers[0].biomeId = 2;
	PlacementSpeciesDesc second{ layers[0].species[0] };
	second.meshGuid = Guid{ 0x3333ull, 0x4444ull };
	second.weight = F(3.0f); // 3:1
	layers[0].species.push_back(second);
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 5;
	const PlacementBakeResult r{ BakePlacementFull(input) };
	// バイオーム 1 のセクタ 0 には置かれない(境界テクセル x=128 は両セクタに属するので x ≥ 127 は許容)
	for (const PlacedInstanceResult& i : r.sectors[0].instances)
	{
		EXPECT_GE(FF(i.x), 127.0f);
	}
	ASSERT_GT(r.sectors[1].instances.size(), 20u);
	size_t sp1{ 0 };
	for (const PlacedInstanceResult& i : r.sectors[1].instances)
	{
		if (i.speciesIndex == 1) ++sp1;
	}
	const float ratio{ static_cast<float>(sp1) / static_cast<float>(r.sectors[1].instances.size()) };
	EXPECT_GT(ratio, 0.55f);
	EXPECT_LT(ratio, 0.95f);
}

// バイオームの格納層はプロジェクトのバイオーム表が決める(Id 属性 = Paint0..3)。専用 BiomeId 層と同じ最近傍の一致判定。
TEST(PlacementBake, BiomeFilterReadsConfiguredLayer)
{
	TestWorld world{};
	world.Build(2, 1, [](float, float) { return 30.0f; });
	world.SetPaint0([](float x, float) { return static_cast<uint8_t>(x < 128.0f ? 1 : 2); }); // 属性(Id)にバイオームを塗った
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	layers[0].biomeId = 2;
	layers[0].biomeLayer = static_cast<uint8_t>(PlacementWorldDataLayer::Paint0);
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 5;
	const PlacementBakeResult r{ BakePlacementFull(input) };
	for (const PlacedInstanceResult& i : r.sectors[0].instances)
	{
		EXPECT_GE(FF(i.x), 127.0f);
	}
	EXPECT_GT(r.sectors[1].instances.size(), 20u);
}

// バイオーム指定があるのに格納層が無い(まだ塗っていない)= どこにも置かない。「塗る前は全域に生える」を作らない。
TEST(PlacementBake, BiomeFilterWithoutLayerPlacesNothing)
{
	TestWorld world{};
	world.Build(2, 1, [](float, float) { return 30.0f; });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 3.0f) };
	layers[0].biomeId = 2;
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 5;
	const PlacementBakeResult none{ BakePlacementFull(input) };
	EXPECT_TRUE(none.sectors[0].instances.empty());
	EXPECT_TRUE(none.sectors[1].instances.empty());
	layers[0].biomeId = 0xFF; // 指定なし = 制約なし
	const PlacementBakeResult any{ BakePlacementFull(input) };
	EXPECT_GT(any.sectors[0].instances.size() + any.sectors[1].instances.size(), 20u);
}

TEST(PlacementBake, ProductRoundTripAndOccupancy)
{
	TestWorld world{};
	world.Build(2, 2, [](float x, float z) { return 20.0f + 0.1f * x + 0.05f * z; });
	std::vector<PlacementLayerDesc> layers{ MakeTreeLayer(1, 2.0f) };
	layers[0].rootPatchRadius = F(1.5f);
	layers[0].rootPatchHeight = F(0.1f);
	PlacementBakeInput input{};
	input.worldData = &world.view;
	input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
	input.seed = 2;
	const PlacementBakeResult r{ BakePlacementFull(input) };
	const PlacementProductBuild build{ WritePlacementProduct(r, input.layers, Guid{ 5, 6 }, 1.0f, 2.0f, 3.0f, 2) };
	// blob は kProductAlignment 整列が前提(ProductStorage 相当)。テストでは整列コピーで開く。
	std::vector<std::byte> aligned(build.blob.size() + kProductAlignment);
	std::byte* base{ aligned.data() };
	while (reinterpret_cast<uintptr_t>(base) % kProductAlignment != 0) ++base;
	std::memcpy(base, build.blob.data(), build.blob.size());
	const std::optional<ProductView<PlacementProduct>> opened{ ProductView<PlacementProduct>::Open(Span<const std::byte>{ base, build.blob.size() }) };
	ASSERT_TRUE(opened.has_value());
	const ProductView<PlacementProduct>& view{ *opened };
	const PlacementProduct& root{ view.Root() };
	EXPECT_EQ(root.sectorsX, 2u);
	EXPECT_EQ(root.terrainGuid, (Guid{ 5, 6 }));
	const std::optional<Span<const PlacementTypeRecord>> typesOpt{ view.TryResolve(root.types) };
	ASSERT_TRUE(typesOpt.has_value());
	const Span<const PlacementTypeRecord> types{ *typesOpt };
	ASSERT_EQ(types.size(), 1u);
	EXPECT_EQ(types[0].meshGuid, layers[0].species[0].meshGuid);
	const std::optional<Span<const PlacementSectorRecord>> sectorsOpt{ view.TryResolve(root.sectors) };
	ASSERT_TRUE(sectorsOpt.has_value());
	const Span<const PlacementSectorRecord> sectors{ *sectorsOpt };
	ASSERT_EQ(sectors.size(), 4u);
	size_t total{ 0 };
	for (size_t s = 0; s < sectors.size(); ++s)
	{
		const PlacementSectorRecord& rec{ sectors[s] };
		ASSERT_EQ(rec.instanceCount, r.sectors[s].instances.size());
		if (rec.instanceCount == 0) continue;
		ASSERT_LT(rec.instanceChunk, build.bulks.size());
		ASSERT_LT(rec.idChunk, build.bulks.size());
		const auto* inst{ reinterpret_cast<const PlacedInstanceProduct*>(build.bulks[rec.instanceChunk].data()) };
		const auto* ids{ reinterpret_cast<const PlacedInstanceIdProduct*>(build.bulks[rec.idChunk].data()) };
		for (uint32_t i = 0; i < rec.instanceCount; ++i)
		{
			const PlacedInstanceDecoded d{ DecodePlacedInstance(rec, inst[i], root.sectorSize) };
			const PlacedInstanceResult& src{ r.sectors[s].instances[i] };
			EXPECT_NEAR(d.x, FF(src.x), 0.003f);
			EXPECT_NEAR(d.z, FF(src.z), 0.003f);
			EXPECT_NEAR(d.y, FF(src.y), rec.rangeY / 65535.0f + 1e-3f);
			EXPECT_NEAR(d.scale, FF(src.scale), 2e-3f);
			EXPECT_EQ(inst[i].rotation, src.rotation);
			EXPECT_EQ(ids[i].candidateId, src.candidateId);
			EXPECT_EQ(ids[i].parentIndex, kPlacementInvalidIndex);
			EXPECT_GE(d.x, rec.boundsMinX - 1e-3f);
			EXPECT_LE(d.x, rec.boundsMaxX + 1e-3f);
			++total;
		}
	}
	EXPECT_EQ(total, CountAll(r));
	// 副作用: 根元パッチと占有マスク
	std::vector<PlacementRootPatch> patches{};
	CollectPlacementRootPatches(r, input.layers, patches);
	EXPECT_EQ(patches.size(), CountAll(r));
	std::vector<uint8_t> occupancy{};
	uint32_t ow{}, oh{};
	BuildPlacementOccupancy(r, input.layers, occupancy, ow, oh);
	EXPECT_EQ(ow, 257u);
	EXPECT_EQ(oh, 257u);
	size_t occupied{ 0 };
	for (const uint8_t v : occupancy) occupied += v ? 1 : 0;
	EXPECT_GT(occupied, CountAll(r) * 4); // 半径 ≥ 1.6 m の円 ≈ 8 テクセル以上
	const PlacedInstanceResult& first{ r.sectors[0].instances.empty() ? r.sectors[1].instances[0] : r.sectors[0].instances[0] };
	EXPECT_EQ(occupancy[static_cast<size_t>(FixedRound(first.z)) * ow + static_cast<size_t>(FixedRound(first.x))], 255u);
}
