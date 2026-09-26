#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>

namespace zen
{
	/**
	* 制御点の補間の決め方。**区間 i → i+1 の形は始点 i の種類で決まる**(Linear / Constant)。
	* 曲線系(Auto / Curve / CurveBreak)の違いは接線の出どころだけ。
	*/
	ZNENUM()
	enum class SplinePointType : uint8_t
	{
		/** 接線を前後の点から自動で決める(Catmull-Rom)。保存された接線は読まない。 */
		Auto = 0,
		/** 手で決めた接線。入と出は同じ向き・同じ長さ(片方を動かすともう片方が追従する)。 */
		Curve,
		/** 手で決めた接線。入と出を別々に持つ(角を作れる)。 */
		CurveBreak,
		/** 次の点まで直線。 */
		Linear,
		/** 次の点まで値を保つ(次の点で瞬間移動する)。 */
		Constant,
	};

	/**
	* スプラインの制御点 1 つ(Docs/Design/Spline.md §2)。座標は**所有エンティティのローカル空間**。
	* 接線は Hermite の接線(区間のパラメータ 0..1 あたりの変化量)。ベジエの制御点に直すと
	* 「位置 ± 接線 / 3」で、エディタのハンドルもそこに描く。
	*/
	ZNSTRUCT()
	struct ZNENGINE_API SplinePoint final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		/** この点へ入ってくる側の接線(前の区間の終端)。 */
		ZNPROPERTY()
		Vector3f arriveTangent{ 0.0f, 0.0f, 0.0f };
		/** この点から出ていく側の接線(次の区間の始端)。 */
		ZNPROPERTY()
		Vector3f leaveTangent{ 0.0f, 0.0f, 0.0f };
		ZNPROPERTY()
		SplinePointType type{ SplinePointType::Auto };
	};
}
