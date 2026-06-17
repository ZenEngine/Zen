#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <ZnCore/Containers/Span.h>

namespace zen::rhi
{
	class DeviceNull;
	class CommandContextNull;

	/**
	* Null RHI のコマンドキュー。GPU が無いため Submit は即時完了扱い。
	* フェンス値だけは単調増加させ、SyncPoint の IsValid()/順序付けが成り立つようにする。
	*/
	class ZNRHI_API CommandQueueNull final
	{
	public:
		CommandQueueNull(DeviceNull& device, CommandQueueType commandQueueType)
			: _device{ device }
			, _commandQueueType{ commandQueueType }
		{
		}

		CommandQueueNull(const CommandQueueNull&) = delete;
		CommandQueueNull& operator=(const CommandQueueNull&) = delete;

		ResultCode Init() { return ResultCode::Success; }

		/** コンテキストを即「完了」とみなしてプールへ返却し、単調増加した SyncPoint を返す。 */
		SyncPoint Submit(zen::Span<CommandContextNull* const> contexts);

		void WaitGpu(SyncPoint) {}

		[[nodiscard]] bool IsFenceComplete(uint64_t) { return true; }
		void WaitForFenceValueOnCpu(uint64_t) {}
		void ProcessSubmissions() {}

		uint64_t Signal() { return ++_lastSubmittedFenceValue; }
		void WaitIdle() {}

		[[nodiscard]] DeviceNull& GetDevice() const { return _device; }
		[[nodiscard]] CommandQueueType GetQueueType() const { return _commandQueueType; }
		[[nodiscard]] uint64_t GetLastSubmittedFenceValue() const { return _lastSubmittedFenceValue; }

	private:
		DeviceNull& _device;
		CommandQueueType _commandQueueType;
		uint64_t _lastSubmittedFenceValue{ 0 };
	};
}
