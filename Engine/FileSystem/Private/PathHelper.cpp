#include <ZnFileSystem/PathHelper.h>

namespace zen
{
    namespace PathHelper
    {
        String ConvertRelativePathToFull(StringView path)
        {
            return String();
        }

        namespace detail
        {
            String CombineInternal(const StringView* paths, std::size_t numPaths)
            {
                std::size_t pathLength{ numPaths };
                for (std::size_t i{ 0 }; i < numPaths; ++i)
                {
                    pathLength += paths[i].size();
                }

                String result;
                result.reserve(pathLength);
                result += paths[0];

                for (std::size_t j{ 1 }; j < numPaths; ++j)
                {
                    result += '/';
                    result += paths[j];
                }

                return result;
            }
        }
    }
}

