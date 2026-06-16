#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <memory>

namespace zen
{
	using TaskFunction = InplaceFunction<void(), 128>;

	struct TaskSystemDesc final
	{
		uint32_t workerCount{ 0 };
		StringView debugName{ u8"TaskSystem" };
	};

	class ZNCORE_API TaskHandle final
	{
	public:
		TaskHandle() = default;

		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] bool IsComplete() const noexcept;
		void Wait() const;

	private:
		struct State;

		explicit TaskHandle(std::shared_ptr<State> state) noexcept;

		std::shared_ptr<State> _state{};

		friend class TaskSystem;
	};

	class ZNCORE_API TaskSystem final
	{
	public:
		explicit TaskSystem(const TaskSystemDesc& desc = {});
		~TaskSystem();

		TaskSystem(const TaskSystem&) = delete;
		TaskSystem& operator=(const TaskSystem&) = delete;

		[[nodiscard]] TaskHandle Launch(StringView name, TaskFunction function);

		void Shutdown();

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept;
		[[nodiscard]] bool IsShutdownRequested() const noexcept;

		[[nodiscard]] static uint32_t GetRecommendedWorkerCount() noexcept;

	private:
		class Impl;

		std::unique_ptr<Impl> _impl;
	};
}
