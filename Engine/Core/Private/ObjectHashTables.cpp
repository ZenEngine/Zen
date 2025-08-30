#include <mutex>

namespace zen
{
	class ObjectHashTables final
	{
	public:
		static ObjectHashTables& GetInstance()
		{
			static ObjectHashTables instance{};
			return instance;
		}

	private:
		std::mutex _mutex{};
	};
}