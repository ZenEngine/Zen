#pragma once
#include <ZnCore/Misc/Api.h>

#if defined(ZEN_NET_DLL)
	#if defined(ZEN_NET_EXPORTS)
		#define ZNNET_API ZEN_API_EXPORT
	#else
		#define ZNNET_API ZEN_API_IMPORT
	#endif
#else
	#define ZNNET_API
#endif
