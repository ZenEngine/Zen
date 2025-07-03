#pragma once
#include <ZnMinimalCore/String.h>
#include <ZnMinimalCore/StringView.h>
#include <utility>
#include <iterator>

namespace zen
{
    namespace PathHelper
    {
        namespace detail
        {
            String CombineInternal(const StringView* paths, std::size_t numPaths);
        }

        String ConvertRelativePathToFull(StringView path);

        template<typename... Paths>
        String Combine(Paths&&... paths)
        {
            const StringView pathViews[]{ StringView(std::forward<Paths>(paths))... };
            return detail::CombineInternal(pathViews, std::size(pathViews));
        }
    }
}