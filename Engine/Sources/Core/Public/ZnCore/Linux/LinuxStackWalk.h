#pragma once

#include <ZnCore/PlatformBase/PlatformBaseStackWalk.h>

namespace zen
{
	using LinuxStackWalk = detail::PlatformBaseStackWalk;
	using PlatformStackWalk = LinuxStackWalk;
}
