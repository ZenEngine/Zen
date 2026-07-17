#pragma once
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstring>

namespace zen
{
	/**
	* POD レコード配列を bindless SRV で公開する Upload 常駐バッファ(旧 DeferredRenderer::SetLights の
	* grow+upload を一般化)。
	*
	* MaxFramesInFlight 本のリングで多重化する: GPU は最大 (MaxFramesInFlight-1) フレーム前の
	* コマンドを実行中なので、単一バッファへの毎フレーム memcpy は「実行中の読み取りへの上書き」
	* になる(内容が同一なら無害だが、変化した瞬間に破れたデータを読む=ちらつき)。Upload のたびに
	* スロットを進め、Srv() は最後に書いたスロットを返す。変更時のみ Upload でも毎フレーム Upload
	* でも安全(record 側は Srv() を毎回引き直す規約 — キャッシュ禁止)。
	*
	* 容量不足はスロット単位で再生成して SRV を取り直す。count==0 はバッファ温存で count だけ 0
	* (シェーダはループしない)。
	*/
	template<typename TRecord>
	class TGpuUploadArray final
	{
	public:
		explicit TGpuUploadArray(rhi::Device& device) noexcept
			: _device{ device }
		{
		}

		~TGpuUploadArray()
		{
			for (Slot& slot : _slots)
			{
				if (slot.buffer.IsValid()) { _device.DestroyBuffer(slot.buffer); }
			}
		}

		TGpuUploadArray(const TGpuUploadArray&) = delete;
		TGpuUploadArray& operator=(const TGpuUploadArray&) = delete;

		void Upload(const TRecord* records, uint32_t count)
		{
			_count = count;
			if (count == 0)
			{
				return;
			}
			_cursor = (_cursor + 1) % rhi::MaxFramesInFlight;
			Slot& slot{ _slots[_cursor] };
			if (count > slot.capacity)
			{
				if (slot.buffer.IsValid()) { _device.DestroyBuffer(slot.buffer); }
				rhi::BufferDesc desc{};
				desc.sizeInBytes = static_cast<uint64_t>(count) * sizeof(TRecord);
				desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
				desc.memory = rhi::MemoryAccess::Upload;
				slot.buffer = _device.CreateBuffer(desc);
				slot.srv = _device.GetSrvIndex(slot.buffer);
				slot.capacity = count;
			}
			// スロットは MaxFramesInFlight 周期で再利用 = その GPU 読み取りは BeginFrame の fence で完了済み。
			std::memcpy(_device.GetMappedAddress(slot.buffer), records, static_cast<size_t>(count) * sizeof(TRecord));
		}

		[[nodiscard]] uint32_t Srv() const noexcept { return _slots[_cursor].srv; }
		[[nodiscard]] uint32_t Count() const noexcept { return _count; }

	private:
		struct Slot final
		{
			rhi::BufferHandle buffer{};
			uint32_t srv{ rhi::InvalidBindlessIndex };
			uint32_t capacity{ 0 };
		};

		rhi::Device& _device;
		Slot _slots[rhi::MaxFramesInFlight]{};
		uint32_t _cursor{ 0 };
		uint32_t _count{ 0 };
	};
}
