#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <cstdint>

/**
* Patches 層 / Splines 層のラスタライズ(Docs/Design/ProceduralLandscape.md §3.1 Patch/Spline・§9 L6)。純関数・I/O なし。
* パッチ(円 / 角丸矩形)とスプライン(折れ線の道路/川/尾根)を **Paint 層と同じ表現**(int16 高さ差分 + u8 マテリアル ID
* + u8 重み)へ焼く。合成は既存の ComposeTerrainEditLayers が唯一の合成器のまま(層の差分 = 目標高さ − ベース)。
*
* 規則(決定的・順序依存):
*  - テクセル (x,z) の位置はサンプル座標そのもの(float(x), float(z))。パッチ/スプラインの寸法もテクセル単位。
*  - フォールオフ重み w ∈ [0,1]: 内側 1、外縁で 0。円 = 楕円正規化距離 n の (1−n)/falloff を smoothstep、
*    角丸矩形 = SDF(内側が負)を falloff × min(halfSize) の帯で smoothstep。falloff=0 は硬い縁。
*  - 目標高さ target はベースから始め、パッチを priority 昇順(同値は配列順)、次いでスプラインを priority 昇順に
*    逐次適用(w=0 のものは飛ばす。矩形版もこれで全体版と同じ演算列になる):
*      Alpha    : target = target + (value − target) × w           (value = 目標高さ)
*      Additive : target = target + value × w                      (value = 差分。順序無関係)
*      Min      : target = target + (min(target, value) − target) × w
*      Max      : target = target + (max(target, value) − target) × w
*    パッチの value = heightValue(+ sourceHeights のバイリニア標本。ローカル uv ∈ [0,1]² で貼る)。
*  - スプラインは最近傍セグメントへ射影し(t を clamp)、幅/高さ/法肩/落ち込みを t で線形補間する。
*    距離 d ≤ halfWidth: w=1・value=height。halfWidth < d < halfWidth+shoulder: s=(d−halfWidth)/shoulder、
*    value = height + embankmentDrop × s、w = 1 − smoothstep(s)。それ以上は寄与なし。
*  - 差分 = (target − base) / heightUnit を「±0.5 して 0 方向へ切り捨て」で int16 に丸め(BrushApply と同じ)、int16 に clamp。
*    ベースが穴(FLT_MAX)なら差分 0・ID 0・重み 0。
*  - マテリアル: 適用順に、materialId ≠ 0xFF かつ w × weightScale ≥ 0.5 のものが ID を置き換え、重み = その
*    w × weightScale × 255(+0.5 切り捨て)。該当なしは ID 0 / 重み 0(合成器は重み < 128 で置換しない)。
*/
namespace zen
{
	enum class TerrainPatchBlend : uint8_t
	{
		Alpha = 0,
		Additive = 1,
		Min = 2,
		Max = 3,
	};

	enum class TerrainPatchShape : uint8_t
	{
		Circle = 0,      // 楕円(halfSizeX × halfSizeZ)
		RoundedRect = 1, // 角丸矩形(cornerRadius)
	};

	inline constexpr uint8_t kTerrainPatchNoMaterial{ 0xFF };
	/** 属性ペイント無し(TerrainPatchDesc::paintSlot)。 */
	inline constexpr uint8_t kTerrainPatchNoPaint{ 0xFF };

	/** パッチ 1 個(寸法はテクセル単位、高さは m)。 */
	struct TerrainPatchDesc final
	{
		TerrainPatchShape shape{ TerrainPatchShape::Circle };
		float centerX{ 0.0f };
		float centerZ{ 0.0f };
		float halfSizeX{ 1.0f };
		float halfSizeZ{ 1.0f };
		float rotationRadians{ 0.0f }; // ローカル軸を +Y 周りに回す(XZ 平面。正 = X→Z 向き)
		float cornerRadius{ 0.0f };    // RoundedRect の角半径(テクセル)
		float falloff{ 0.0f };         // 0..1(半サイズに対する外縁の減衰帯の比率)
		TerrainPatchBlend blend{ TerrainPatchBlend::Alpha };
		int32_t priority{ 0 };
		float heightValue{ 0.0f };     // Alpha/Min/Max = 目標高さ(m)、Additive = 差分(m)
		uint8_t materialId{ kTerrainPatchNoMaterial };
		float weightScale{ 1.0f };     // 0..1(マテリアル重みの倍率)
		const float* sourceHeights{ nullptr }; // 任意: sourceW×sourceH の高さテクスチャ(m)。heightValue に加算
		uint32_t sourceW{ 0 };
		uint32_t sourceH{ 0 };
		// ---- 属性ペイント(ProceduralLandscape.md §13.15 地形ボリューム)----
		uint8_t paintSlot{ kTerrainPatchNoPaint }; // WorldData Paint スロット 0..3(0xFF = 塗らない)
		uint8_t paintValue{ 0 };                   // 0..255
		TerrainPatchBlend paintBlend{ TerrainPatchBlend::Alpha }; // Alpha = 値へ被覆率で寄せる / Additive = 値×被覆率を足す / Min・Max = 片方向
	};

	/** スプライン制御点(位置/幅/法肩はテクセル単位、高さ/落ち込みは m)。 */
	struct TerrainSplinePoint final
	{
		float x{ 0.0f };
		float z{ 0.0f };
		float halfWidth{ 1.0f };
		float height{ 0.0f };
		float shoulder{ 0.0f };       // halfWidth の外側の減衰帯(テクセル)
		float embankmentDrop{ 0.0f }; // 法肩の外縁での高さ変化(m。負 = 下がる)
	};

	struct TerrainSplineDesc final
	{
		Span<const TerrainSplinePoint> points{};
		bool closed{ false };
		TerrainPatchBlend blend{ TerrainPatchBlend::Alpha };
		int32_t priority{ 0 };
		uint8_t materialId{ kTerrainPatchNoMaterial };
	};

	/** パッチ / スプラインの保守的な AABB(サンプル座標、場の範囲 [0,w)×[0,h) に clamp)。dirty 矩形の導出用。 */
	[[nodiscard]] TerrainWorldDataRect TerrainPatchBounds(const TerrainPatchDesc& patch, uint32_t width, uint32_t height) noexcept;
	[[nodiscard]] TerrainWorldDataRect TerrainSplineBounds(const TerrainSplineDesc& spline, uint32_t width, uint32_t height) noexcept;

	/** 1 テクセルのパッチのフォールオフ重み(0..1)。テスト/GPU 参照用。 */
	[[nodiscard]] float TerrainPatchWeight(const TerrainPatchDesc& patch, float x, float z) noexcept;

	/**
	* 全体ラスタライズ。出力 3 配列は w×h 行優先、nullptr 可(省略)。
	* baseHeights = 下位層の合成結果(穴 = FLT_MAX)。
	*/
	void RasterizeTerrainPatchLayer(
		const float* baseHeights, uint32_t width, uint32_t height,
		Span<const TerrainPatchDesc> patches, Span<const TerrainSplineDesc> splines, float heightUnit,
		int16_t* outHeightDelta, uint8_t* outMaterialId, uint8_t* outWeight);

	/** 矩形 [x0,x1)×[z0,z1) だけ(AABB が交差するパッチ/スプラインのみ評価)。全体版と矩形内でバイト一致する契約。 */
	void RasterizeTerrainPatchLayerRect(
		const float* baseHeights, uint32_t width, uint32_t height,
		Span<const TerrainPatchDesc> patches, Span<const TerrainSplineDesc> splines, float heightUnit,
		uint32_t x0, uint32_t z0, uint32_t x1, uint32_t z1,
		int16_t* outHeightDelta, uint8_t* outMaterialId, uint8_t* outWeight);

	/** スプライン占有マスク(halfWidth 以内 = 1、他 0)。Road/Water 距離場の種。 */
	void RasterizeSplineMask(uint32_t width, uint32_t height, Span<const TerrainSplineDesc> splines, uint8_t* outOccupancy);

	/**
	* パッチの属性ペイント(§13.15)。paintSlot == slot のパッチを priority 昇順に、被覆率 w(TerrainPatchWeight)で field(u8 width×height)へ
	* 塗る: Alpha = v + (value − v)·w / Additive = v + value·w / Max = max(v, Alpha) / Min = min(v, Alpha)。+0.5 で丸め。
	* 決定的(全実装が同じ float 式・同じ順)。cook と live diff が同じ関数を呼ぶ。
	*/
	void RasterizeTerrainPatchPaint(uint32_t width, uint32_t height, Span<const TerrainPatchDesc> patches, uint8_t slot, uint8_t* field);
}
