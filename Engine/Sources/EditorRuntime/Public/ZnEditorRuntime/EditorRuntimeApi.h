#pragma once
#include <ZnCore/Misc/Api.h>

// EditorRuntime モジュールの公開API注釈(per-module方式。EngineApi.h と同形)。
#if defined(ZEN_EDITORRUNTIME_DLL)
	#if defined(ZEN_EDITORRUNTIME_EXPORTS)
		#define ZNEDITORRUNTIME_API ZEN_API_EXPORT
	#else
		#define ZNEDITORRUNTIME_API ZEN_API_IMPORT
	#endif
#else
	#define ZNEDITORRUNTIME_API
#endif
