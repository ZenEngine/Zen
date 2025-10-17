#include <ZnMinimalCore/Math/Vector3.h>

namespace zen
{
	const Vector3f Vector3f::Zero{ 0.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::One{ 1.0f, 1.0f, 1.0f };
	const Vector3f Vector3f::Forward{ 0.0f, 0.0f, -1.0f };
	const Vector3f Vector3f::Backward{ 0.0f, 0.0f, 1.0f };
	const Vector3f Vector3f::Left{ -1.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::Right{ 1.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::Up{ 0.0f, 1.0f, 0.0f };
	const Vector3f Vector3f::Down{ 0.0f, -1.0f, 0.0f };
}