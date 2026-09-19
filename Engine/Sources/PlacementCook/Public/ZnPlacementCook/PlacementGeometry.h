#pragma once
// 焼き専用の整数幾何(Docs/Design/ProceduralLandscape.md §6.2「接地・交差判定」: Jolt を使わない)。
// ハイトフィールドの固定小数双一次・法線・球/カプセル/箱の交差・四元数(smallest-three)。すべて Q16.16。
#include <ZnPlacementCook/PlacementTypes.h>
#include <cstdint>

namespace zen
{
	/** 1 層の整数テクセル(最近傍・clamp)。層なしは false。 */
	[[nodiscard]] bool PlacementLoadTexel(const PlacementWorldDataView& view, PlacementWorldDataLayer layer,
		int32_t tx, int32_t tz, uint32_t& outValue) noexcept;

	/**
	* 双一次(固定小数)。x, z = 地形原点基準 m(Q16.16)。出力 = 正規化値 0..1(u8/u16 を最大値で割る)。
	* Height 層は offset/scale を掛けて m を返す。層なし/範囲外(負)は false。
	*/
	[[nodiscard]] bool PlacementSampleWorldData(const PlacementWorldDataView& view, PlacementWorldDataLayer layer,
		Fixed x, Fixed z, Fixed& outValue) noexcept;

	/** 高さ(m)。Height 層なしは false。 */
	[[nodiscard]] bool PlacementSampleHeight(const PlacementWorldDataView& view, Fixed x, Fixed z, Fixed& outY) noexcept;

	/**
	* 地形法線(中央差分・固定小数。正規化済み)。Height 層なしは +Y。
	* 差分幅 = Height 層 1 テクセル。
	*/
	struct FixedVec3 final { Fixed x{ 0 }, y{ kFixedOne }, z{ 0 }; };
	[[nodiscard]] FixedVec3 PlacementSampleNormal(const PlacementWorldDataView& view, Fixed x, Fixed z) noexcept;
	/** 法線の傾き tan(= √(nx²+nz²) / ny)。ny ≤ 0 は飽和。 */
	[[nodiscard]] Fixed PlacementNormalSlopeTan(const FixedVec3& n) noexcept;

	/** 個体の交差判定用の形(XZ 円 + Y 区間。Capsule/Box は XZ 円 + 高さ区間に丸める = 保守的)。 */
	struct PlacementCollider final
	{
		Fixed x{ 0 }, z{ 0 };
		Fixed radius{ 0 };  // XZ 半径(スケール込み)
		Fixed yMin{ 0 }, yMax{ 0 };
	};
	[[nodiscard]] PlacementCollider MakePlacementCollider(const PlacementSpeciesDesc& species, Fixed x, Fixed y, Fixed z, Fixed scale) noexcept;
	/** 2 形が交差するか(XZ 距離² ≤ (r1+r2)² かつ Y 区間が重なる)。 */
	[[nodiscard]] bool PlacementCollidersOverlap(const PlacementCollider& a, const PlacementCollider& b) noexcept;
	/** 円がセクタ矩形 [sx, sx+128) × [sz, sz+128) から margin 以上はみ出すか。 */
	[[nodiscard]] bool PlacementColliderProtrudes(const PlacementCollider& c, int32_t sectorX, int32_t sectorZ, Fixed margin) noexcept;
	/** 円がセクタ矩形と交差するか(隣セクタの固定コライダ選別)。 */
	[[nodiscard]] bool PlacementColliderTouchesSector(const PlacementCollider& c, int32_t sectorX, int32_t sectorZ) noexcept;

	/** 固定小数四元数。 */
	struct FixedQuat final { Fixed x{ 0 }, y{ 0 }, z{ 0 }, w{ kFixedOne }; };
	[[nodiscard]] FixedQuat FixedQuatMul(const FixedQuat& a, const FixedQuat& b) noexcept;
	[[nodiscard]] FixedQuat FixedQuatNormalize(const FixedQuat& q) noexcept;
	/** Y 軸回り yaw(ラジアン Q16.16)。 */
	[[nodiscard]] FixedQuat FixedQuatFromYaw(Fixed yawRadians) noexcept;
	/** +Y を n へ向ける最短回転(n は正規化済み)。 */
	[[nodiscard]] FixedQuat FixedQuatFromUpToNormal(const FixedVec3& n) noexcept;
	/** nlerp(identity → q, t)。 */
	[[nodiscard]] FixedQuat FixedQuatNlerpFromIdentity(const FixedQuat& q, Fixed t) noexcept;
	/**
	* smallest-three パック(32 bit): bit 30..31 = 省略成分 index(最大絶対値)、残り 3 成分を 10 bit 符号付き
	* (1/√2 を 511 に写す)で下位から順に。省略成分は正になるよう符号を揃える。
	*/
	[[nodiscard]] uint32_t PackSmallestThree(const FixedQuat& q) noexcept;
	[[nodiscard]] FixedQuat UnpackSmallestThree(uint32_t packed) noexcept;

	/** 個体の最終回転(§5.2 placeRules: yaw + alignToNormal)。 */
	[[nodiscard]] uint32_t PlacementComputeRotation(const PlacementRulesDesc& rules, const FixedVec3& normal, Fixed yawRadians) noexcept;
}
