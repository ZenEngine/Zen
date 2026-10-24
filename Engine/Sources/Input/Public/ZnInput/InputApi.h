#pragma once

#include <ZnCore/Misc/Api.h>

#if defined(ZEN_INPUT_DLL)
#	if defined(ZEN_INPUT_EXPORTS)
#		define ZNINPUT_API ZEN_API_EXPORT
#	else
#		define ZNINPUT_API ZEN_API_IMPORT
#	endif
#else
#	define ZNINPUT_API
#endif
