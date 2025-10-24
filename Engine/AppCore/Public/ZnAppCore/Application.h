#pragma once

#if ZEN_PLATFORM_WINDOWS
#include "Windows/WindowsApplication.h"
#else
#include "Null/NullApplication.h"
#endif