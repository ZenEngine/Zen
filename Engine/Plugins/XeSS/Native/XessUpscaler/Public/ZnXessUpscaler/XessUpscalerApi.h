#pragma once
#include <ZnCore/Misc/Api.h>

// XessUpscaler モジュールの公開 API 注釈(per-module 方式。RendererApi.h と同形)。
// Debug=DLL / 非Debug=モノリシック Lib は CommonProject(ModuleApiName)が決める。
#if defined(ZEN_XESSUPSCALER_DLL)
	#if defined(ZEN_XESSUPSCALER_EXPORTS)
		#define ZNXESSUPSCALER_API ZEN_API_EXPORT
	#else
		#define ZNXESSUPSCALER_API ZEN_API_IMPORT
	#endif
#else
	#define ZNXESSUPSCALER_API
#endif
