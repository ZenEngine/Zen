#pragma once

#include <ZnCore/Misc/Api.h>

#if defined(ZEN_IMAGE_DLL)
	#if defined(ZEN_IMAGE_EXPORTS)
		#define ZNIMAGE_API ZEN_API_EXPORT
	#else
		#define ZNIMAGE_API ZEN_API_IMPORT
	#endif
#else
	#define ZNIMAGE_API
#endif
