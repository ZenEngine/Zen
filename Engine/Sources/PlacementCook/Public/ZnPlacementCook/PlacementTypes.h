#pragma once
// 焼き込み配置(Docs/Design/ProceduralLandscape.md §5 レイヤー定義 / §6 焼き)の入力型。
// すべて整数・固定小数(Q16.16)= 決定経路(§6.2)。float の設計値(m・度・本/100m²)は cook 側(エディタ/焼きホスト)で
// ここへ量子化して渡す。座標系: 地形原点基準の m(Q16.16)。セクタ = 128 m。
#include <ZnPlacementCook/FixedPoint.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <vector>

namespace zen
{
	inline constexpr int32_t kPlacementSectorMeters{ 128 };
	inline constexpr Fixed kPlacementSectorFixed{ FixedFromInt(kPlacementSectorMeters) };
	/** footprint 格子の最大分割(2^8 = 256 セル/セクタ = 0.5 m)。 */
	inline constexpr uint32_t kPlacementMaxFootprintLog2{ 8 };
	inline constexpr uint32_t kPlacementMaxChildDepth{ 3 };
	inline constexpr uint32_t kPlacementMaxAttempts{ 8 };

	/**
	* WorldData 層の並び(§4.1)。焼き(CPU 決定実装)と GPU バックエンドが同じ index で読む。
	* 全層とも「量子化済み整数テクセル」(Height = u16、他 = u8)。
	*/
	enum class PlacementWorldDataLayer : uint8_t
	{
		Height = 0,         // u16(offset/scale で m へ)
		Slope = 1,          // u8(deg/90)
		Curvature = 2,      // u8(128 中心)
		MaterialId = 3,     // u8
		Flow = 4,           // u8
		Occlusion = 5,      // u8
		DistanceWater = 6,  // u8
		DistanceRoad = 7,   // u8
		DistanceObject = 8, // u8(焼き最終集合由来。Runtime tier 専用入力)
		Occupancy = 9,      // u8(0/255)
		Paint0 = 10,
		Paint1 = 11,
		Paint2 = 12,
		Paint3 = 13,
		BiomeId = 14,       // u8
		BiomeWeight = 15,   // u8
		Relief = 16,        // u8(128 中心 = 周りの平均と同じ高さ)
		SunExposure = 17,   // u8(0..1)
		Count = 18,
	};
	inline constexpr uint32_t kPlacementWorldDataLayerCount{ static_cast<uint32_t>(PlacementWorldDataLayer::Count) };

	/**
	* 1 層の整数テクセル場(地形全体・その層の論理 mip 解像度)。texelsPerSector = 1 セクタあたりのテクセル数
	* (0.5 m 層 = 256、1 m = 128、2 m = 64、4 m = 32)。行優先 z 外側。サンプル数 = セクタ数 × texelsPerSector + 1
	* (境界共有。無い場合は +1 無しでも clamp で読める)。data == nullptr = 層なし。
	*/
	struct PlacementWorldDataLayerView final
	{
		const void* data{ nullptr };
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		uint32_t texelsPerSector{ 0 };
		uint8_t bytesPerTexel{ 1 }; // 1 = u8 / 2 = u16
	};

	/** 地形全体の WorldData(整数)。 */
	struct PlacementWorldDataView final
	{
		PlacementWorldDataLayerView layers[kPlacementWorldDataLayerCount]{};
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		Fixed heightOffset{ 0 }; // m(Height u16 → m: offset + u16/65535 × scale)
		Fixed heightScale{ kFixedOne };
	};

	enum class PlacementTier : uint8_t { Baked = 0, Runtime = 1 };
	enum class PlacementColliderShape : uint8_t { Sphere = 0, Capsule = 1, Box = 2 };
	enum class PlacementYawMode : uint8_t { Random = 0, Slope = 1, Wind = 2 };
	enum class PlacementCollision : uint8_t { None = 0, Static = 1, Entity = 2 };

	/** 種(メッシュ/Prefab)。weight = 種の選択重み(Q16.16、相対)。 */
	struct PlacementSpeciesDesc final
	{
		Guid meshGuid{};
		Fixed weight{ kFixedOne };
		PlacementColliderShape collider{ PlacementColliderShape::Sphere };
		Fixed colliderRadius{ kFixedOne };     // m(XZ 半径。Box は半幅の最大)
		Fixed colliderHalfHeight{ kFixedOne }; // m(Capsule/Box の半高。Sphere は radius)
		/** viability → スケール(0..1 を [min, max] へ。sizeByViability ランプは線形)。 */
		Fixed sizeByViabilityMin{ kFixedOne };
		Fixed sizeByViabilityMax{ kFixedOne };
	};

	struct PlacementRulesDesc final
	{
		Fixed alignToNormal{ 0 };         // 0..1
		PlacementYawMode yaw{ PlacementYawMode::Random };
		Fixed scaleMin{ kFixedOne };
		Fixed scaleMax{ kFixedOne };
		Fixed sink{ 0 };                  // m(接地の埋め込み)
		PlacementCollision collision{ PlacementCollision::None };
		uint8_t attempts{ 1 };            // 1..kPlacementMaxAttempts
		Fixed maxProtrusion{ 0 };         // m(相 A のはみ出し上限)
		Fixed slopeLimitTan{ 0 };         // 0 = 制限なし。地形法線の傾き tan がこれを超える場所には置かない
	};

	struct PlacementBudgetDesc final
	{
		uint32_t maxPerSector{ 0xFFFFFFFFu };
		uint8_t qualityTier{ 0 }; // 0 = Low でも残す … 2 = High のみ(essential=true では無視)
	};

	/** viability 式(§5.3)の命令。レジスタ機械(Fixed × 16)。 */
	enum class PlacementOpCode : uint8_t
	{
		Const = 0,          // dst = p0
		WorldData = 1,      // dst = 層 layer の双一次値(0..1。Height は m)
		Range = 2,          // dst = a が [p0, p1] なら 1、外側は p2 幅の smoothstep で 0 へ
		Curve = 3,          // dst = 区分線形(curvePoints[p0 .. p0+p1) = (x,y) 対)(a)
		Noise = 4,          // dst = 値ノイズ(x × p0, z × p0, seed + p1)
		ParentDistance = 5, // dst = 親からの距離(m。根は 0)
		BiomeWeight = 6,    // dst = バイオーム重み(0..1)
		Mul = 7,            // dst = a × b
		Add = 8,            // dst = a + b
		Max = 9,
		Min = 10,
		Lerp = 11,          // dst = lerp(a, b, c)
		Remap = 12,         // dst = remap(a: [p0,p1] → [p2,p3])
		Invert = 13,        // dst = 1 − a
		Smoothstep = 14,    // dst = smoothstep((a − p0) / (p1 − p0))
		Threshold = 15,     // dst = a ≥ p0 ? 1 : 0
		Output = 16,        // 出力 = saturate(a)
	};

	struct PlacementInstr final
	{
		PlacementOpCode op{ PlacementOpCode::Const };
		uint8_t dst{ 0 };
		uint8_t a{ 0 };
		uint8_t b{ 0 };
		uint8_t c{ 0 };
		uint8_t layer{ 0 }; // WorldData の層
		Fixed p0{ 0 };
		Fixed p1{ 0 };
		Fixed p2{ 0 };
		Fixed p3{ 0 };
	};
	inline constexpr uint32_t kPlacementRegisterCount{ 16 };

	struct PlacementViabilityProgram final
	{
		std::vector<PlacementInstr> instrs{};
		std::vector<Fixed> curvePoints{}; // (x, y) 対の平坦列
	};

	/** 配置レイヤー(§5.2)。children は同じレイヤー列の index。 */
	struct PlacementLayerDesc final
	{
		Guid layerGuid{};
		uint32_t latticeVersion{ 1 };
		PlacementTier tier{ PlacementTier::Baked };
		bool essential{ false };
		uint8_t footprintLog2{ 3 };       // セル = 128 m / 2^k(3 = 16 m)
		Fixed density{ kFixedOne };       // 本 / 100 m²
		uint16_t exclusionGroup{ 0 };     // 0 = 全体と排他
		Fixed priorityRadius{ 0 };
		int32_t priority{ 0 };
		/**
		* 生える場所のバイオーム(ProceduralLandscape.md §5.1)。biomeLayer の WorldData 層(u8)が biomeId と一致するテクセルだけ。
		* 0xFF = どのバイオームでも(制約なし)。層が無い = 値 0(どのバイオームでもない)= 指定があれば置かない。
		* biomeLayer = バイオームを格納する層(既定 = 専用の BiomeId 層。プロジェクトのバイオーム表が Id 属性 = Paint0..3 を指せばその層)。
		*/
		uint8_t biomeId{ 0xFF };
		uint8_t biomeLayer{ static_cast<uint8_t>(PlacementWorldDataLayer::BiomeId) };
		std::vector<PlacementSpeciesDesc> species{};
		PlacementViabilityProgram viability{};
		PlacementRulesDesc rules{};
		PlacementBudgetDesc budget{};
		/** 子生成(親側の定義): children = 子レイヤー index、childCount = 親 1 個あたりの試行数、childOffsetMax = 相対距離上限(m)。
		* 子レイヤー側の density は「親 1 個あたりの期待本数」として読む(採用確率 = density / childCount)。 */
		std::vector<uint32_t> children{};
		Fixed childOffsetMax{ 0 };
		uint8_t childCount{ 0 };
		/** 副作用(§6.3 手順 6): 根元パッチ半径/高さ(0 = 無し)。 */
		Fixed rootPatchRadius{ 0 };
		Fixed rootPatchHeight{ 0 };
	};

	/** 台帳(§6.5)。 */
	enum class PlacementOverrideOp : uint8_t { Delete = 0, Move = 1, Pin = 2 };

	struct PlacementOverride final
	{
		uint64_t candidateId{ 0 };
		PlacementOverrideOp op{ PlacementOverrideOp::Delete };
		uint32_t layerIndex{ 0 };
		uint32_t speciesIndex{ 0 };
		int32_t currentSectorX{ 0 };
		int32_t currentSectorZ{ 0 };
		Fixed x{ 0 }, y{ 0 }, z{ 0 }; // Move/Pin の実体(地形原点基準 m)
		Fixed scale{ kFixedOne };
		uint32_t rotation{ 0 };       // smallest-three
		uint16_t seed{ 0 };
	};

	/** 焼き結果の個体(product の 16 B と同じ情報。位置は Fixed = セクタ内の量子化前)。 */
	struct PlacedInstanceResult final
	{
		uint64_t candidateId{ 0 };
		uint64_t parentId{ 0 };
		uint32_t layerIndex{ 0 };
		uint32_t speciesIndex{ 0 };
		Fixed x{ 0 }, y{ 0 }, z{ 0 };
		Fixed scale{ kFixedOne };
		uint32_t rotation{ 0 };  // smallest-three(PlacementGeometry.h)
		uint16_t viability{ 0 }; // 採用時の viability
		uint16_t seed{ 0 };
		uint8_t flags{ 0 };      // PlacedInstanceFlags
		uint8_t depth{ 0 };      // 0 = 根
	};

	/** product 個体フラグ(u8)。 */
	enum PlacedInstanceFlags : uint8_t
	{
		kPlacedFlagQualityMask = 0x03, // 品質 tier(0..2)
		kPlacedFlagEssential = 0x04,
		kPlacedFlagPinned = 0x08,      // 台帳で固定(Move/Pin)
		kPlacedFlagProtruding = 0x10,  // 相 A のはみ出し個体
		kPlacedFlagCollision = 0x20,   // 衝突体登録(Static)
	};

	/** セクタごとの焼き結果。 */
	struct PlacedSectorResult final
	{
		int32_t sectorX{ 0 };
		int32_t sectorZ{ 0 };
		std::vector<PlacedInstanceResult> instances{};
		uint64_t inputHash{ 0 }; // dirty 判定用(入力のハッシュ)
	};
}
