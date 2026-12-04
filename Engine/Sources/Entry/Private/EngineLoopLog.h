#pragma once
#include <ZnCore/Logging/Log.h>

namespace zen
{
	// EngineLoop と、その開発用コンソール(*Console.cpp)が共有するログカテゴリ。定義は EngineLoop.cpp。
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogEngineLoop, Info, All);
}
