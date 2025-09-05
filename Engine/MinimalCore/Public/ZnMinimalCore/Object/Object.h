#pragma once

namespace zen
{
	class RflClass;

	class Object
	{
	public:
		Object(RflClass* rflClass)
			: _rflClass{ rflClass }
		{
		}

		RflClass* GetClass() const { return _rflClass; }

	private:
		RflClass* _rflClass;
	};
}