#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <array>
#include <cstdint>

/**
* カラーグレーディングの式(Docs/Design/ColorGrading.md §4)。CPU 側の正本:
* - パスの定数(ColorGradeGpuConstants = ZnShaders.PostProcess.ColorGrade の ColorGradeConstants と同じ並び)を Params から作る。
* - テストの参照(ApplyColorGradeReference = シェーダと同じ手順を CPU で行う)。
* 色空間: シーンは Rec.709 リニア(D65)。グレードは AP1(ACES の作業原色・D60 白)の ACEScct で行う。
*/
namespace zen::colorgrade
{
	using Float3 = std::array<float, 3>;
	/** 3×3(行優先。out = M × in)。 */
	using Matrix3 = std::array<float, 9>;

	/** パスの定数(float4 × 12 = 192B)。シェーダの ColorGradeConstants と一致させる。 */
	struct ColorGradeGpuConstants final
	{
		float inRow0[4]{ 1, 0, 0, 0 }; // Rec.709 リニア → ホワイトバランス済み AP1 リニア(行。w は未使用)
		float inRow1[4]{ 0, 1, 0, 0 };
		float inRow2[4]{ 0, 0, 1, 0 };
		float outRow0[4]{ 1, 0, 0, 0 }; // AP1 リニア → Rec.709 リニア
		float outRow1[4]{ 0, 1, 0, 0 };
		float outRow2[4]{ 0, 0, 1, 0 };
		float lift[4]{ 0, 0, 0, 0 };     // チャンネルごとの実効値(rgb。w は未使用)
		float gammaExponent[4]{ 1, 1, 1, 0 }; // 2^(−gamma_c)
		float gain[4]{ 1, 1, 1, 0 };
		float offset[4]{ 0, 0, 0, 0 };
		float contrast{ 1.0f };
		float pivot{ ColorGradingParams::kDefaultPivot };
		float saturation{ 1.0f };
		uint32_t enabled{ 0 };           // 0 = グレードしない(既定値。計算を丸ごと飛ばす)
		float hueCos{ 1.0f };
		float hueSin{ 0.0f };
		float pad0{ 0.0f };
		float pad1{ 0.0f };
	};
	static_assert(sizeof(ColorGradeGpuConstants) == 192);

	/** ACEScct の符号化 / 復号(AP1 リニアの成分ごと)。 */
	[[nodiscard]] ZNRENDERER_API float AcesCctEncode(float linear) noexcept;
	[[nodiscard]] ZNRENDERER_API float AcesCctDecode(float cct) noexcept;

	[[nodiscard]] ZNRENDERER_API Matrix3 Multiply(const Matrix3& a, const Matrix3& b) noexcept;
	[[nodiscard]] ZNRENDERER_API Float3 Transform(const Matrix3& m, const Float3& v) noexcept;

	/** Rec.709(D65)リニア → AP1(D60)リニア(Bradford で白を合わせる)と、その逆。 */
	[[nodiscard]] ZNRENDERER_API Matrix3 Rec709ToAp1() noexcept;
	[[nodiscard]] ZNRENDERER_API Matrix3 Ap1ToRec709() noexcept;

	/**
	* ホワイトバランス(AP1 リニアの 3×3)。「色温度 temperature・ティント tint の光で照らした白」を白へ戻す(Bradford)。
	* 白の色度は黒体の軌跡(Krystek の近似。1000〜15000 K)、ティントは軌跡に直交する向きのずれ(±100 = Δuv ±0.02)。
	* 6500 K・ティント 0 は単位行列(基準の白も同じ式で求める)。
	*/
	[[nodiscard]] ZNRENDERER_API Matrix3 WhiteBalanceAp1(float temperature, float tint) noexcept;

	/** Params(解決済み)からパスの定数を作る。Sanitized を通す。既定値なら enabled = 0。 */
	[[nodiscard]] ZNRENDERER_API ColorGradeGpuConstants MakeGpuConstants(const ColorGradingParams& params) noexcept;

	/** ACEScct の値へ Primaries(Offset → Lift → Gain → Gamma → コントラスト → 彩度・色相)を掛ける(§4 の 3〜8)。 */
	[[nodiscard]] ZNRENDERER_API Float3 GradeAcesCct(const ColorGradeGpuConstants& constants, const Float3& cct) noexcept;

	/** シェーダと同じ手順の参照(Rec.709 リニア → Rec.709 リニア)。enabled = 0 なら入力のまま。 */
	[[nodiscard]] ZNRENDERER_API Float3 ApplyColorGradeReference(const ColorGradeGpuConstants& constants, const Float3& rec709) noexcept;
}
