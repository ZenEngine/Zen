#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/PathHelper.h>
#include <cstddef>

namespace zen
{
    namespace PathHelper
    {
        String ConvertRelativePathToFull([[maybe_unused]] StringView path)
        {
            // @TODO: 未実装。カレントディレクトリ基準の絶対パス化と"." ".."の正規化を行う。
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

