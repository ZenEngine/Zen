#pragma once
#include <ZnCore/Misc/Api.h>

#if defined(ZEN_ASSET_DLL)
	#if defined(ZEN_ASSET_EXPORTS)
		#define ZNASSET_API ZEN_API_EXPORT
	#else
		#define ZNASSET_API ZEN_API_IMPORT
	#endif
#else
	#define ZNASSET_API
#endif
