#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Memory/FrameTempAllocator.h>

namespace zen
{
	template<typename T>
	using TempArray = TArray<T, FrameTempAllocator>;
}
