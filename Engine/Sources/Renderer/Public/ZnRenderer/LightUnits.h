#pragma once
#include <cmath>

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

	/**
	* HDRI 環境(cooked TextureCube)のピクセル値 1.0 が表す**輝度 cd/m²**。
	*
	* .hdr / .exr の環境マップは相対輝度で書かれていて絶対単位を持たない。一方でシーンカラーは
	* 「物理値 × kLightPreExposure」の空間(ライトは lux/cd をそのまま通す)なので、キューブの生値を
	* そのまま IBL/背景に流すと**桁が合わない**。手続きスカイ(大気散乱)は太陽 lux から作られていて
	* 物理空間にいるため、HDRI 環境へ切り替えた瞬間だけ数 EV 明るく跳ねる — これがマニュアル露出の
	* アセットプレビューで「やたら明るい」として出ていた。
	*
	* 1.0 = 晴天の空の代表輝度(1 万 cd/m²)とみなす。個々の HDRI の差は環境強度
	* (SkyLightFeature::SetCubeSourceTransform / preview.envintensity)で合わせる。
	*/
	inline constexpr float kHdriUnitLuminance{ 10000.0f };

	/** HDRI の生値 → シーンカラー空間(= 物理輝度 × プリ露出)の係数。 */
	inline constexpr float kHdriToSceneRadiance{ kHdriUnitLuminance * kLightPreExposure };

	/**
	* 露出の基準: 測光した輝度を**トーンマップ前のどの値へ写すか**。0.18 = ミドルグレー。
	* 写真式の exposure = 1/(1.2·2^EV100) はこれを 0.104 に置くため約 0.79 EV 暗くなる。
	* 自動露出(シェーダ定数 middleGray)とマニュアル露出が共有する唯一の定義。
	*/
	inline constexpr float kMiddleGray{ 0.18f };

	/**
	* 物理 EV100 → 計測空間 EV100。シーンカラーの輝度は物理値 × kLightPreExposure なので、
	* EV も同じだけ下がる。物理単位で書かれた設定(minEv100/manualEV100 等)は**必ずここを通す**
	* — 通し忘れると約 16 EV ずれる(2026-09 に manual 露出で実際に起きた)。
	*/
	[[nodiscard]] inline float PhysicalEv100ToMeasurement(const float physicalEv100) noexcept
	{
		return physicalEv100 + std::log2(kLightPreExposure);
	}

	/**
	* 計測空間 EV100 → 線形露出倍率。EV100 が指す輝度(L = 12.5·2^EV100/100)を middleGray へ写す。
	* AutoExposure.slang の CsAutoExposureReduce と同じ式(片方だけ変えると Auto/Manual がずれる)。
	*/
	[[nodiscard]] inline float ExposureFromEv100(const float measurementEv100,
		const float middleGray = kMiddleGray) noexcept
	{
		return middleGray / (0.125f * std::exp2(measurementEv100));
	}
}
