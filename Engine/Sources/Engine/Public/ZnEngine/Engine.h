#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Subsystems/EngineSubsystem.h>

namespace zen
{
	class ZNENGINE_API Engine
	{
	public:
		Engine();
		~Engine();

		Engine(const Engine&) = delete;
		Engine& operator=(const Engine&) = delete;
		Engine(Engine&&) noexcept = delete;
		Engine& operator=(Engine&&) noexcept = delete;

		/** サブシステムを登録する。追加引数は T の ctor へ渡される(ctor 注入。SubsystemCollection.h 参照)。 */
		template<class T, class... Args>
		void RegisterSubsystem(Args&&... args)
		{
			_subsystems.Register<T>(std::forward<Args>(args)...);
		}

		template<class T>
		[[nodiscard]] T* GetSubsystem()
		{
			return _subsystems.Get<T>();
		}

		template<class T>
		[[nodiscard]] const T* GetSubsystem() const
		{
			return _subsystems.Get<T>();
		}

		template<class T>
		[[nodiscard]] T& GetRequiredSubsystem()
		{
			return _subsystems.GetRequired<T>();
		}

		template<class T>
		[[nodiscard]] const T& GetRequiredSubsystem() const
		{
			return _subsystems.GetRequired<T>();
		}

		[[nodiscard]] EngineSubsystemCollection& Subsystems() noexcept { return _subsystems; }
		[[nodiscard]] const EngineSubsystemCollection& Subsystems() const noexcept { return _subsystems; }

		[[nodiscard]] bool InitializeSubsystems() { return _subsystems.Initialize(); }
		void DeinitializeSubsystems() { _subsystems.Deinitialize(); }

	private:
		EngineSubsystemCollection _subsystems;
	};
}
