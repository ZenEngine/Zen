#include <source_location>
#include <stacktrace>

namespace zen
{
	class Debug
	{
	public:
		void Hoge(std::source_location sourceLocation = std::source_location::current())
		{

			// ログをフラッシュ。
		}
	};
}