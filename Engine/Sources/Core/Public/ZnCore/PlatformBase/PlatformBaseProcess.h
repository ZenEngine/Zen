#pragma once
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnCore/Hal/Platform.h>
#include <ZnCore/Duration.h>

#if ZEN_TARGET_CPU_ARCH_X64
	#include <xmmintrin.h>
#endif

namespace zen
{
	namespace detail
	{
		class PlatformBaseProcess
		{
		public:
			static void SpinLoop();
		};

		inline void PlatformBaseProcess::SpinLoop()
		{
#if ZEN_TARGET_CPU_ARCH_X64
			_mm_pause();
#elif ZEN_TARGET_CPU_ARCH_ARM64
#if defined(_MSC_VER) && !defined(__clang__)
			__yield();
#else
			__builtin_arm_yield();
#endif
#else
#error Unsupported platform.
#endif
		}
	}
}