#pragma once
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainWorldDataRect
#include <cstdint>

/**
* 地形 Field のスタック評価の純関数(Docs/Design/TerrainFields.md §3)。I/O なし。
*
* 行は下から順に 1 行ずつ場(u8 w×h)へ合成する。既定の合成 = **上書き**:
*   結果 = 下 × (1 − 強さ) + 目標 × 強さ     (u8 の整数式: (下 × (255 − s) + 目標 × s + 127) / 255)
* 型ごと: Weight / Vector2(成分ごと)= 上の式。Id = 強さ ≥ 128 で目標の ID に置換(混ぜない)。
* 共通基盤は正規化しない(独立した Field の和に意味は無い。材質の混ぜ方は地表合成が持つ)。
*
* 行の種類(値と強さの出どころ):
* - 手描き: テクセルごとの 目標 u8 + 強さ u8(ブラシが書く)。
* - 参照:   他の Field の値(物理単位の float)を [inMin, inMax] → [outMin, outMax] へ線形変換(両端で clamp)した値を強さ 255 で上書き。
* - ボリューム: 呼び手が RasterizeTerrainPatchPaint で場へ直接合成する(ボリュームの Alpha の塗り方 = 同じ上書きの式)。
*
* 決定性: 整数式 + 参照の変換は float の固定演算列(/fp:precise の TU)。差分更新(矩形)== 全体計算のバイト一致。
*/
namespace zen
{
	enum class TerrainFieldKind : uint8_t
	{
		Weight = 0,
		Id = 1,
		Vector2 = 2,
	};

	/** 1 テクセルの上書き(Weight / Vector2 の 1 成分)。 */
	[[nodiscard]] inline uint8_t ComposeTerrainFieldOverwrite(uint8_t below, uint8_t target, uint8_t strength) noexcept
	{
		return static_cast<uint8_t>((static_cast<uint32_t>(below) * (255u - strength) + static_cast<uint32_t>(target) * strength + 127u) / 255u);
	}

	/** 1 テクセルの上書き(型ごと。Id は強さ ≥ 128 で置換)。 */
	[[nodiscard]] inline uint8_t ComposeTerrainFieldTexel(TerrainFieldKind kind, uint8_t below, uint8_t target, uint8_t strength) noexcept
	{
		if (kind == TerrainFieldKind::Id)
		{
			return strength >= 128u ? target : below;
		}
		return ComposeTerrainFieldOverwrite(below, target, strength);
	}

	/**
	* 手描きの行を場へ合成する(矩形 rect の内側だけ。空 = 全体)。target / strength = w×h u8(行優先)。
	* strength == nullptr は何もしない(= 描かれていない)。
	*/
	void ComposeTerrainFieldPaintRow(TerrainFieldKind kind, const uint8_t* target, const uint8_t* strength,
		uint32_t width, uint32_t height, const TerrainWorldDataRect& rect, uint8_t* field);

	/** 参照の行の変換(物理単位の入力 → 0..1 の値)。 */
	struct TerrainFieldReferenceParams final
	{
		float inMin{ 0.0f };
		float inMax{ 1.0f };
		float outMin{ 0.0f };
		float outMax{ 1.0f };
	};

	/** 参照の変換 1 点(0..1 → u8 = round(v × 255))。inMax == inMin は段差(x ≥ inMin で outMax)。 */
	[[nodiscard]] uint8_t EvaluateTerrainFieldReference(float source, const TerrainFieldReferenceParams& params) noexcept;

	/**
	* 参照の行を場へ合成する(強さ 255 の上書き = 下を置き換える)。source = w×h の物理単位の値(傾斜の度・高さの m など)。
	* 穴(FLT_MAX)のテクセルは下の値のまま。Id の場は変換後の値を ID として置く。
	*/
	void ComposeTerrainFieldReferenceRow(TerrainFieldKind kind, const float* source, const TerrainFieldReferenceParams& params,
		uint32_t width, uint32_t height, const TerrainWorldDataRect& rect, uint8_t* field);
}
