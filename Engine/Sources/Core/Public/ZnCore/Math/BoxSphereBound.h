#pragma once
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	struct BoxSphereBounds final
	{
		Vector3f center{ Vector3f::Zero };
		Vector3f boxHalfExtent{ Vector3f::Zero };
		float sphereRadius{ 0.0f };
	};
}