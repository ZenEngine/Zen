#pragma once
#include <cstdint>

namespace zen
{
    class RflClass;

	enum class PropertyFlags : uint64_t
	{
		None = 0u,
		Deprecated = 0x0000000020000000, ///< 非推奨プロパティ
	};
}

#define ZEN_GENERATED_BODY(...)

#define DETAIL_ZEN_DECLARE_CLASS() \
public: \
	inline static zen::RflClass* StaticClass() \
    { \
        return nullptr; \
    }
