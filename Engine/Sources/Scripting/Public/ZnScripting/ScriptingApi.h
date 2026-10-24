#pragma once
#include <ZnCore/Misc/Api.h>

#if defined(ZEN_SCRIPTING_DLL)
	#if defined(ZEN_SCRIPTING_EXPORTS)
		#define ZNSCRIPTING_API ZEN_API_EXPORT
	#else
		#define ZNSCRIPTING_API ZEN_API_IMPORT
	#endif
#else
	#define ZNSCRIPTING_API
#endif
