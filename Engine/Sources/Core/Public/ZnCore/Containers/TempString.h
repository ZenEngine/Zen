#pragma once

#include <ZnCore/Containers/String.h>
#include <ZnCore/Memory/FrameTempAllocator.h>

namespace zen
{
	using TempAnsiString = TString<char, FrameTempAllocator>;
	using TempWideString = TString<wchar_t, FrameTempAllocator>;
	using TempUtf8String = TString<char8_t, FrameTempAllocator>;
	using TempString = TempUtf8String;
}
