#pragma once

namespace zen
{
	/**
	* ライトのプリ露出係数(物理光量 → FP16 内部レンジ)。
	* Directional=lux / Point・Spot=cd の物理値をこの係数で落としてから GpuLight に書く
	* (晴天日中 ~10 万 lux → 内部 ~1.5。UE の PreExposure と同じ狙い)。
	*
	* **シーンカラーの輝度は物理値 × これ**になるため、輝度から EV を導く処理(自動露出の
	* クランプ/計測レンジ等)を「物理 EV100」の値で設定する場合は log2(kLightPreExposure) ≈ -16.03
	* のシフトで計測空間へ変換すること(AutoExposurePass::FillConstants 参照)。
	* 書き込み側(RenderSceneBinder::SyncLight)と読み側の唯一の共有点なのでここ 1 箇所で定義する。
	*/
	inline constexpr float kLightPreExposure{ 1.5e-5f };
}
