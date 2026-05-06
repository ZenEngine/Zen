#include "CommandListPoolD3D12.h"
#include "DeviceD3D12.h"
#include "CommandQueueD3D12.h"
#include "CommandListD3D12.h"

namespace zen::rhi
{
	CommandAllocatorPoolD3D12::~CommandAllocatorPoolD3D12() = default;

	CommandAllocatorD3D12* CommandAllocatorPoolD3D12::Rent(DeviceD3D12& device, CommandQueueType commandQueueType)
	{
		std::lock_guard <std::mutex> lock{ _mutex };
		CommandAllocatorD3D12* element{ nullptr };
		if (!_availables.empty())
		{
			element = _availables.front();
			_availables.pop();
		}

		if (element == nullptr)
		{
			element = _elements.emplace_back(std::make_unique<CommandAllocatorD3D12>(device, commandQueueType)).get();
		}

		return element;
	}

	CommandListPoolD3D12::~CommandListPoolD3D12() = default;

	CommandListD3D12* CommandListPoolD3D12::Rent(DeviceD3D12& device, CommandQueueType commandQueueType)
	{
		std::lock_guard <std::mutex> lock{ _mutex };
		CommandListD3D12* element{ nullptr };
		if (!_availables.empty())
		{
			element = _availables.front();
			_availables.pop();
		}

		if (element == nullptr)
		{
			element = _elements.emplace_back(std::make_unique<CommandListD3D12>(device, commandQueueType)).get();
		}

		return element;
	}

}
