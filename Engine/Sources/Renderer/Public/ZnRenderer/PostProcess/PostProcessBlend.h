#pragma once
#include <bit>
#include <cstdint>

/**
* ポストプロセス設定の合成(BlendOverridden)が使う補間ヘルパ。
*
* ポストプロセスの設定 struct は「値 + `override_<項目名>` の bool : 1」を持ち、`BlendOverridden(dst, src, alpha)` が
* **src のフラグが立っている項目だけ** dst を src へ alpha ぶん寄せる(0 = dst のまま / 1 = src)。
* 補間の意味(線形 / 段差 / 逆数空間)は型から推論せず、各 struct の BlendOverridden にこのヘルパで明示する。
* 設計: Docs/Design/PostProcessRegistry.md。
*/
namespace zen::pp
{
	/** 有限値か(NaN / ±∞ でない)。ビット表現で判定する(値の比較で書くと浮動小数点の最適化設定で消えることがある)。 */
	[[nodiscard]] constexpr bool IsFiniteValue(const float value) noexcept
	{
		return (std::bit_cast<uint32_t>(value) & 0x7F800000u) != 0x7F800000u;
	}

	/** 設定値の後始末(各 Params の Sanitized 用): 有限でなければ fallback、有限なら [low, high] へ収める。 */
	[[nodiscard]] constexpr float FixValue(const float value, const float fallback, const float low, const float high) noexcept
	{
		if (!IsFiniteValue(value)) { return fallback; }
		return value < low ? low : (value > high ? high : value);
	}

	/** 線形補間。強度・EV・角度など、値の空間でそのまま混ぜてよいもの。 */
	[[nodiscard]] constexpr float BlendLinear(const float current, const float target, const float alpha) noexcept
	{
		return current + (target - current) * alpha;
	}

	/**
	* 段差(alpha >= 0.5 で target を採用)。bool / enum / 個数など、中間値に意味が無いもの。
	* Volume の境界で値が飛ぶので、滑らかに出入りさせたい効果の on/off には使わない(強度 0 を中立値にする)。
	*/
	template<typename T>
	[[nodiscard]] constexpr T BlendStep(const T& current, const T& target, const float alpha) noexcept
	{
		return alpha >= 0.5f ? target : current;
	}

	/**
	* 逆数空間(1/x)での線形補間。合焦距離のように、見た目の変化が距離の逆数(diopter)に比例するもの。
	* 例: 1m と 3m の中点は 2m ではなく 1.5m。current / target は正であること(0 以下は target をそのまま返す)。
	*/
	[[nodiscard]] constexpr float BlendReciprocal(const float current, const float target, const float alpha) noexcept
	{
		// 除数は必ず正の値にしてから割る(早期 return の形だと、定数 0 を渡した呼び出しがインライン展開されたときに
		// MSVC が到達しない除算へ C4723「0 除算」を出す = /WX で止まる)。
		const bool valid{ current > 0.0f && target > 0.0f };
		const float safeCurrent{ valid ? current : 1.0f };
		const float safeTarget{ valid ? target : 1.0f };
		const float reciprocal{ BlendLinear(1.0f / safeCurrent, 1.0f / safeTarget, alpha) };
		return (valid && reciprocal > 0.0f) ? 1.0f / reciprocal : target;
	}
}
