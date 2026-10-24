#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>

namespace zen
{
	class ZNEDITORRUNTIME_API EditorEngine final
	{
	public:
		EditorEngine();
		~EditorEngine();

		EditorEngine(const EditorEngine&) = delete;
		EditorEngine& operator=(const EditorEngine&) = delete;
		EditorEngine(EditorEngine&&) noexcept = delete;
		EditorEngine& operator=(EditorEngine&&) noexcept = delete;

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

		[[nodiscard]] EditorSubsystemCollection& Subsystems() noexcept { return _subsystems; }
		[[nodiscard]] const EditorSubsystemCollection& Subsystems() const noexcept { return _subsystems; }

		[[nodiscard]] bool InitializeSubsystems() { return _subsystems.Initialize(); }
		void DeinitializeSubsystems() { _subsystems.Deinitialize(); }

	private:
		EditorSubsystemCollection _subsystems;
	};
}
