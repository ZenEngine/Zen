#include <ZnRhi/D3D12/CommandQueueD3D12.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/D3D12/CommandContextD3D12.h>
#include <ZnRhi/D3D12/DeviceD3D12.h>
#include "ConvertersD3D12.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/InplaceVector.h>
#include <ZnCore/NarrowCast.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ZnCore/Profiling/Profiler.h>
#include <utility>
#include <memory>

namespace zen::rhi
{
	namespace
	{
		[[nodiscard]] const char* ToQueueName(CommandQueueType type)
		{
			switch (type)
			{
			case CommandQueueType::Compute: return "Compute";
			case CommandQueueType::Copy: return "Copy";
			case CommandQueueType::Graphics:
			default: return "Graphics";
			}
		}
	}
}

namespace zen::rhi
{
	//----------------------------------------------------------------------
	// FenceD3D12
	//----------------------------------------------------------------------

	FenceD3D12::FenceD3D12()
	{
		_fenceCompleteEvent = ::CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	}

	FenceD3D12::~FenceD3D12()
	{
		if (_fenceCompleteEvent)
		{
			::CloseHandle(_fenceCompleteEvent);
			_fenceCompleteEvent = nullptr;
		}
	}

	bool FenceD3D12::Init(ID3D12Device* device)
	{
		return SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress())));
	}

	void FenceD3D12::SetEventOnCompletionAndWait(uint64_t fenceValue) const
	{
		_fence->SetEventOnCompletion(fenceValue, _fenceCompleteEvent);
		::WaitForSingleObject(_fenceCompleteEvent, INFINITE);
	}

	//----------------------------------------------------------------------
	// CommandAllocatorD3D12
	//----------------------------------------------------------------------

	CommandAllocatorD3D12::CommandAllocatorD3D12(ID3D12Device* device, CommandQueueType commandQueueType)
		: _commandQueueType{ commandQueueType }
	{
		device->CreateCommandAllocator(ToD3D12CommandListType(commandQueueType), IID_PPV_ARGS(_commandAllocator.GetInitAddress()));
	}

	//----------------------------------------------------------------------
	// CommandQueueD3D12
	//----------------------------------------------------------------------

	CommandQueueD3D12::CommandQueueD3D12(DeviceD3D12& device, CommandQueueType commandQueueType)
		: _device{ device }
		, _commandQueueType{ commandQueueType }
	{
	}

	ResultCode CommandQueueD3D12::Init()
	{
		ID3D12Device* d3d12Device{ _device.GetD3D12Device() };

		const D3D12_COMMAND_QUEUE_DESC queueDesc
		{
			.Type = ToD3D12CommandListType(_commandQueueType),
			.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
			.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
			.NodeMask = 0
		};

		if (FAILED(d3d12Device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(_commandQueue.GetInitAddress()))))
		{
			return ResultCode::Failure;
		}

		if (!_fence.Init(d3d12Device))
		{
			return ResultCode::Failure;
		}

		// DRED/PIXのレポートで識別できるように名前を付けておく。
		char name[64];
		std::snprintf(name, sizeof(name), "CommandQueue.%s", ToQueueName(_commandQueueType));
		const TStringCast<char8_t> queueName{ StrCast<char8_t>(name) };
		d3d12::SetDebugObjectName(_commandQueue.Get(), queueName.Get());
		std::snprintf(name, sizeof(name), "Fence.%s", ToQueueName(_commandQueueType));
		const TStringCast<char8_t> fenceName{ StrCast<char8_t>(name) };
		d3d12::SetDebugObjectName(_fence.GetD3D12Fence(), fenceName.Get());

		return ResultCode::Success;
	}

	SyncPoint CommandQueueD3D12::Submit(zen::Span<CommandContextD3D12* const> contexts)
	{
		InplaceVector<ID3D12CommandList*, 128> commandLists;
		InFlightSubmission submission{};

		for (CommandContextD3D12* const context : contexts)
		{
			ZEN_EXPECTS(context->GetQueueType() == _commandQueueType);

			// CommandAllocatorはGPU完了まで返却できないため、Submissionに保持して後で返却する。
			submission.allocators.push_back(context->CloseAndDetachAllocator());
			commandLists.push_back(context->GetD3D12CommandList());
		}

		{
			ZEN_PROFILE_ZONE_NAMED("ID3D12CommandQueue::ExecuteCommandLists");
			_commandQueue->ExecuteCommandLists(NarrowCast<uint32_t>(commandLists.size()), commandLists.data());
		}


		// コンテキスト(コマンドリスト)は実行中でもResetできるため、即座にプールへ返却する。
		// https://learn.microsoft.com/ja-jp/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-reset
		for (CommandContextD3D12* const context : contexts)
		{
			_device.ReturnContext(context);
		}

		submission.fenceValue = Signal();
		const SyncPoint syncPoint{ .queue = _commandQueueType, .fenceValue = submission.fenceValue };
		_inFlightSubmissions.emplace_back(std::move(submission));

		return syncPoint;
	}

	void CommandQueueD3D12::WaitGpu(SyncPoint syncPoint)
	{
		const CommandQueueD3D12& otherQueue{ _device.GetQueue(syncPoint.queue) };
		_commandQueue->Wait(otherQueue.GetFence().GetD3D12Fence(), syncPoint.fenceValue);
	}

	bool CommandQueueD3D12::IsFenceComplete(uint64_t fenceValue)
	{
		if (fenceValue > _lastCompletedFenceValue)
		{
			_lastCompletedFenceValue = (std::max)(_lastCompletedFenceValue, _fence.GetCompletedValue());
		}
		return fenceValue <= _lastCompletedFenceValue;
	}

	void CommandQueueD3D12::WaitForFenceValueOnCpu(uint64_t fenceValue)
	{
		if (IsFenceComplete(fenceValue))
		{
			return;
		}
		_fence.SetEventOnCompletionAndWait(fenceValue);

		// デバイスロスト時、フェンスはUINT64_MAXを返す。
		if (_fence.GetCompletedValue() == UINT64_MAX)
		{
			_device.CheckDeviceRemoved();
		}
		_lastCompletedFenceValue = (std::max)(_lastCompletedFenceValue, fenceValue);
	}

	void CommandQueueD3D12::ProcessSubmissions()
	{
		const uint64_t completedFenceValue{ _fence.GetCompletedValue() };
		_lastCompletedFenceValue = (std::max)(_lastCompletedFenceValue, completedFenceValue);

		while (!_inFlightSubmissions.empty() && _inFlightSubmissions.front().fenceValue <= completedFenceValue)
		{
			for (CommandAllocatorD3D12* allocator : _inFlightSubmissions.front().allocators)
			{
				allocator->GetD3D12CommandAllocator()->Reset();
				ReturnAllocator(allocator);
			}
			_inFlightSubmissions.pop_front();
		}
	}

	uint64_t CommandQueueD3D12::Signal()
	{
		const uint64_t fenceValue{ _nextFenceValue++ };
		if (FAILED(_commandQueue->Signal(_fence.GetD3D12Fence(), fenceValue)))
		{
			// SignalはExecuteCommandLists後に最初に失敗が表面化する場所。
			_device.CheckDeviceRemoved();
		}
		_lastSubmittedFenceValue = fenceValue;
		return fenceValue;
	}

	void CommandQueueD3D12::WaitIdle()
	{
		WaitForFenceValueOnCpu(Signal());
		ProcessSubmissions();
	}

	CommandAllocatorD3D12* CommandQueueD3D12::RentAllocator()
	{
		if (!_availableAllocators.empty())
		{
			CommandAllocatorD3D12* allocator{ _availableAllocators.front() };
			_availableAllocators.pop();
			return allocator;
		}
		return _allAllocators.emplace_back(std::make_unique<CommandAllocatorD3D12>(_device.GetD3D12Device(), _commandQueueType)).get();
	}

	void CommandQueueD3D12::ReturnAllocator(CommandAllocatorD3D12* allocator)
	{
		_availableAllocators.push(allocator);
	}
}
