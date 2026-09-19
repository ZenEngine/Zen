#pragma once
// 焼き込み配置(Docs/Design/ProceduralLandscape.md §6)。セクタ = 原子単位、チェッカーボード 2 相(§6.1)、
// 決定性の境界(§6.2)、アルゴリズム(§6.3)。整数/固定小数のみ = どの環境でもバイト一致。
//
// 相 A(sx + sz が偶数)は隣を参照せず解決し maxProtrusion まではみ出せる。相 B は 8 近傍の相 A 最終集合を
// 固定コライダとして受け取り、はみ出し不可。差分再焼き = dirty ∪ (dirty が A ならその 8 近傍 B)を、
// 変更のない A の結果を前回結果から流用して再解決する(全体再焼きとバイト一致 = PlacementIncrementalTest)。
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	struct PlacementBakeInput final
	{
		const PlacementWorldDataView* worldData{ nullptr };
		Span<const PlacementLayerDesc> layers{};
		Span<const PlacementOverride> overrides{};
		uint32_t seed{ 1 };
	};

	/** 副作用(§6.3 手順 6): 根元パッチ。 */
	struct PlacementRootPatch final
	{
		Fixed x{ 0 }, z{ 0 };
		Fixed radius{ 0 };
		Fixed height{ 0 };
		uint32_t layerIndex{ 0 };
	};

	struct PlacementBakeResult final
	{
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		std::vector<PlacedSectorResult> sectors{}; // index = sz × sectorsX + sx
		[[nodiscard]] const PlacedSectorResult* Sector(int32_t sx, int32_t sz) const noexcept;
	};

	[[nodiscard]] constexpr bool IsPlacementSectorPhaseA(int32_t sx, int32_t sz) noexcept { return ((sx + sz) & 1) == 0; }

	/** dirty ∪ (dirty が相 A ならその 8 近傍の相 B)。昇順・重複なし。 */
	void ExpandPlacementDirtySectors(uint32_t sectorsX, uint32_t sectorsZ, Span<const uint32_t> dirty, std::vector<uint32_t>& out);

	/** 領域焼き(§8「領域焼き」)のセクタ矩形(両端を含む)。既定 = 無効 = 全体。 */
	struct PlacementSectorRegion final
	{
		int32_t minX{ 0 };
		int32_t minZ{ 0 };
		int32_t maxX{ -1 };
		int32_t maxZ{ -1 };
		[[nodiscard]] constexpr bool IsValid() const noexcept { return maxX >= minX && maxZ >= minZ; }
		[[nodiscard]] constexpr bool Contains(const int32_t sx, const int32_t sz) const noexcept
		{
			return sx >= minX && sx <= maxX && sz >= minZ && sz <= maxZ;
		}
	};

	/**
	* 前回結果に対して焼き直すセクタを選ぶ(展開済み・重複なし・昇順)。種 = 入力ハッシュが変わったセクタ ∩ region
	* (region 無効 = 全セクタ)。forceRegion = 入力が変わっていなくても region 内を種にする(region 無効なら全セクタ)。
	* 種が相 A なら依存する相 B 近傍を足す(region の外でも足す = 相 B の正しさ)。region の外の dirty は残る
	* (inputHash が古いまま = 次の焼きで拾われる)。
	*/
	void SelectPlacementBakeSectors(const PlacementBakeInput& input, const PlacementBakeResult& previous,
		const PlacementSectorRegion& region, bool forceRegion, std::vector<uint32_t>& out);

	/** 全セクタを焼く。 */
	[[nodiscard]] PlacementBakeResult BakePlacementFull(const PlacementBakeInput& input);

	/**
	* 指定セクタだけ再解決する(相 A → 相 B の順。他の相 A は inout の結果を流用)。
	* sectors は ExpandPlacementDirtySectors 済みであること(呼び手の契約。未拡張だと相 B の入力が古いまま)。
	*/
	void BakePlacementSectors(const PlacementBakeInput& input, Span<const uint32_t> sectors, PlacementBakeResult& inout);

	/** セクタの入力ハッシュ(seed・レイヤー定義・台帳・そのセクタ(+1 テクセル)の全 WorldData)。dirty 判定用。 */
	[[nodiscard]] uint64_t HashPlacementSectorInput(const PlacementBakeInput& input, int32_t sx, int32_t sz);
	/** レイヤー定義列のハッシュ。 */
	[[nodiscard]] uint64_t HashPlacementLayers(Span<const PlacementLayerDesc> layers);

	/** 根元パッチ列(最終集合から)。 */
	void CollectPlacementRootPatches(const PlacementBakeResult& result, Span<const PlacementLayerDesc> layers, std::vector<PlacementRootPatch>& out);

	/**
	* 占有マスク(§4.1 Distance: Object の種。1 m 格子 = texelsPerSector 128)。最終集合の各個体をコライダ半径の円で塗る。
	* out = (sectorsX × 128 + 1) × (sectorsZ × 128 + 1) の u8(0 / 255)。
	*/
	void BuildPlacementOccupancy(const PlacementBakeResult& result, Span<const PlacementLayerDesc> layers, std::vector<uint8_t>& out, uint32_t& outWidth, uint32_t& outHeight);

	/** 2 つの結果が同一か(テスト/CI: 差分 == 全体)。 */
	[[nodiscard]] bool PlacementResultsEqual(const PlacementBakeResult& a, const PlacementBakeResult& b) noexcept;
	/** 結果のハッシュ(環境横断の一致確認)。 */
	[[nodiscard]] uint64_t HashPlacementResult(const PlacementBakeResult& result) noexcept;
}
