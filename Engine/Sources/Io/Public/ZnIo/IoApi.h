#pragma once

#include <ZnCore/Misc/Api.h>

#if defined(ZEN_IO_DLL)
	#if defined(ZEN_IO_EXPORTS)
		#define ZNIO_API ZEN_API_EXPORT
	#else
		#define ZNIO_API ZEN_API_IMPORT
	#endif
#else
	#define ZNIO_API
#endif
