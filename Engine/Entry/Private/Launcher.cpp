#include "Launcher.h"
#include <ZnAppCore/FrameLimiter.h>

namespace zen
{
	int32_t MainRun()
	{
		FrameRateLimiter limitter{ FrameRateLimitStrategy::Yield,  144 };
		while (true)
		{
			limitter.Start();

			limitter.Wait();
		}
		return 0;
	}
}
