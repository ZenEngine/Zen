#pragma once
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/** 接地レイの結果(ワールド座標)。 */
	struct AnimGroundHit final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Vector3f normal{ 0.0f, 1.0f, 0.0f };
	};

	/** 接地レイのフィルタ(Docs/Design/CollisionChannels.md の traceChannel / objectTypeMask と同じ意味)。 */
	struct AnimGroundTraceFilter final
	{
		int32_t traceChannel{ -1 };
		uint32_t objectTypeMask{ 0xFFFFFFFFu };
	};

	/**
	* Foot IK の接地レイの口(Docs/Design/AnimationLayersIk.md §2-9)。Engine は物理を知らないので、物理を持つ側
	* (PhysicsIntegration の WorldPhysicsAttachment)が実装を WorldAnimationAttachment::SetGroundProbe で差し込む。
	* 呼び出しはゲームスレッド(アニメの PreRender tick の IK Gather)から。
	*/
	class IAnimGroundProbe
	{
	public:
		virtual ~IAnimGroundProbe() = default;

		/** origin から unitDirection へ maxDistance までの最近傍のヒット。ヒットなし = false。 */
		[[nodiscard]] virtual bool CastGroundRay(const Vector3f& origin, const Vector3f& unitDirection, float maxDistance,
			const AnimGroundTraceFilter& filter, AnimGroundHit& outHit) const = 0;
	};
}
