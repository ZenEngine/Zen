#pragma once

namespace zen
{
	class World;
	class Actor
	{
	public:
		bool Destroy()
		{
			//GetWorld();
			return true;
		}

		World* GetWorld() const
		{
			return nullptr;
		}

	private:

	};
}