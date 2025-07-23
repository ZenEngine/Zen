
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
	};
}