#pragma once
#include <ZnRhi/Rhi.h>
#include <memory>
#include <vector>
#include <queue>
#include <mutex>
#include <utility>

namespace zen::rhi
{
	class CommandAllocatorD3D12;
	class CommandListD3D12;
	class DeviceD3D12;

	class CommandAllocatorPoolD3D12
	{
	public:
		CommandAllocatorPoolD3D12() = default;
		~CommandAllocatorPoolD3D12();

		CommandAllocatorPoolD3D12(const CommandAllocatorPoolD3D12&) = delete;
		CommandAllocatorPoolD3D12& operator=(const CommandAllocatorPoolD3D12&) = delete;

		CommandAllocatorD3D12* Rent(DeviceD3D12& device, CommandQueueType commandQueueType);

		void Return(CommandAllocatorD3D12* element)
		{
			std::lock_guard <std::mutex> lock{ _mutex };
			_availables.push(element);
		}

	private:
		std::vector<std::unique_ptr<CommandAllocatorD3D12>> _elements;
		std::queue<CommandAllocatorD3D12*> _availables;
		std::mutex _mutex;
	};

	class CommandListPoolD3D12
	{
	public:
		CommandListPoolD3D12() = default;
		~CommandListPoolD3D12();

		CommandListPoolD3D12(const CommandListPoolD3D12&) = delete;
		CommandListPoolD3D12& operator=(const CommandListPoolD3D12&) = delete;

		CommandListD3D12* Rent(DeviceD3D12& device, CommandQueueType commandQueueType);

		void Return(CommandListD3D12* element)
		{
			std::lock_guard <std::mutex> lock{ _mutex };
			_availables.push(element);
		}

	private:
		std::vector<std::unique_ptr<CommandListD3D12>> _elements;
		std::queue<CommandListD3D12*> _availables;
		std::mutex _mutex;
	};
}