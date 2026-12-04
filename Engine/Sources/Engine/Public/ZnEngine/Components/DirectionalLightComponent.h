#pragma once
#include "LightComponent.h"

namespace zen
{
	// 平行光源(太陽光)。
	ZNCLASS(AddComponentMenu = "Rendering/Light/Directional Light")
	class ZNENGINE_API DirectionalLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 ~10万 lux(快晴日中の太陽照度)。intensity は lux(照度)。
		DirectionalLightComponent() { _intensity = 100000.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Directional; }

		// 光源円盤の角半径(度)。鏡面ハイライトを実際の太陽円盤の大きさへ広げる(球面光源と同じ代表方向 + エネルギー正規化)。
		// 0 = 点方向。既定 = 実太陽(視直径 0.533° の半分)。
		void SetAngularRadiusDegrees(float degrees) noexcept { _angularRadiusDegrees = degrees; MarkChanged(); }
		[[nodiscard]] float GetAngularRadiusDegrees() const noexcept { return _angularRadiusDegrees; }

		// 影の範囲(場面の広さで決める値。レベルに保存する)。影を落とすのは先頭の平行光源(太陽)だけ。
		// 品質で縮める・伸ばすのは描画側の倍率(CVar r.Shadow.DistanceScale)で、ここの値は変えない。
		void SetShadowDistance(float meters) noexcept { _shadowDistance = meters; MarkChanged(); }
		[[nodiscard]] float GetShadowDistance() const noexcept { return _shadowDistance; }

		void SetFarShadowDistance(float meters) noexcept { _farShadowDistance = meters; MarkChanged(); }
		[[nodiscard]] float GetFarShadowDistance() const noexcept { return _farShadowDistance; }

		void SetFarShadowReceiverHeight(float meters) noexcept { _farShadowReceiverHeight = meters; MarkChanged(); }
		[[nodiscard]] float GetFarShadowReceiverHeight() const noexcept { return _farShadowReceiverHeight; }

		void SetFarShadowCasterReach(float meters) noexcept { _farShadowCasterReach = meters; MarkChanged(); }
		[[nodiscard]] float GetFarShadowCasterReach() const noexcept { return _farShadowCasterReach; }

	private:
		ZNPROPERTY(Keyable)
		float _angularRadiusDegrees{ 0.2665f };

		// 近景の影(カスケード)が届く距離(カメラから m)。これより先は遠景の影へつなぐ(遠景の影が無ければ影なしへフェード)。
		ZNPROPERTY()
		float _shadowDistance{ 60.0f };

		// 遠景の影(地形が落とす影)の受光範囲(カメラ中心の半径 m)。末尾 10% でフェードする。
		ZNPROPERTY()
		float _farShadowDistance{ 1500.0f };

		// 遠景の影で、地形より高い受光面(建物・橋・木の上)のために取る高さの余白(m)。場面で一番高い構造物の高さに合わせる。
		ZNPROPERTY()
		float _farShadowReceiverHeight{ 300.0f };

		// 遠景の影を落とす地形を、受光範囲の外(太陽の側)へ探しに行く距離の上限(m)。0 = 受光範囲の中の地形だけ。
		ZNPROPERTY()
		float _farShadowCasterReach{ 8000.0f };
	};
}
