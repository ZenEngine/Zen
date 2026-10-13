#pragma once
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	/**
	* POD レコード配列を bindless SRV で公開する Upload 常駐バッファ(旧 DeferredRenderer::SetLights の
	* grow+upload を一般化)。
	*
	* GPU は最大 (MaxFramesInFlight-1) フレーム前のコマンドを実行中なので、単一バッファへの memcpy は
	* 「実行中の読み取りへの上書き」になる(内容が変化した瞬間に破れたデータを読む=ちらつき)。
	* そこで Upload のたびに**別スロット**へ書き、Srv() は最後に書いたスロットを返す。
	*
	* スロットの回収は**フレーム番号**で判定する(Device::FrameCount。BeginFrame(N) は N-MaxFramesInFlight の
	* GPU 完了を待つので、フレーム F で書いたスロットは F+MaxFramesInFlight 以降に安全に再利用できる)。
	* 固定 N 本のリングを「Upload 回数」で回すと、1 フレームに複数回 Upload したとき(複数ライトの同時更新・
	* 複数ビューからの毎ビュー Upload)に GPU が読んでいる最中のスロットへ書いてしまうため、回収可能な
	* スロットが無ければプールを増やす(定常状態では MaxFramesInFlight 〜 数本で安定する)。
	*
	* record 側は Srv() を毎回引き直す規約(キャッシュ禁止)。count==0 はバッファ温存で count だけ 0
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
			const uint64_t frame{ _device.FrameCount() };

			// 回収可能なスロット(最後に GPU へ渡したフレームから MaxFramesInFlight 以上経過)を探す。
			// 同フレームで既に書いたスロットは GPU が(既に記録したコマンドで)読み得るので再利用しない。
			size_t slotIndex{ _slots.size() };
			for (size_t i{ 0 }; i < _slots.size(); ++i)
			{
				const Slot& slot{ _slots[i] };
				if (!slot.used || slot.lastFrame + rhi::MaxFramesInFlight <= frame)
				{
					slotIndex = i;
					break;
				}
			}
			if (slotIndex == _slots.size())
			{
				_slots.emplace_back();
			}
			Slot& slot{ _slots[slotIndex] };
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
			std::memcpy(_device.GetMappedAddress(slot.buffer), records, static_cast<size_t>(count) * sizeof(TRecord));
			slot.used = true;
			slot.lastFrame = frame;
			_current = static_cast<uint32_t>(slotIndex);
		}

		/**
		* 最後に書いたスロットをこのフレームも GPU に読ませる(書き直さずに使い続ける側が毎フレーム呼ぶ。回収の判定をこのフレームから
		* 数え直す)。呼ばないと、MaxFramesInFlight フレーム後の Upload が読み中のスロットへ書く。
		*/
		void Touch() noexcept
		{
			if (!_slots.empty() && _slots[_current].used)
			{
				_slots[_current].lastFrame = _device.FrameCount();
			}
		}

		[[nodiscard]] uint32_t Srv() const noexcept
		{
			return _slots.empty() ? rhi::InvalidBindlessIndex : _slots[_current].srv;
		}
		[[nodiscard]] uint32_t Count() const noexcept { return _count; }

	private:
		struct Slot final
		{
			rhi::BufferHandle buffer{};
			uint32_t srv{ rhi::InvalidBindlessIndex };
			uint32_t capacity{ 0 };
			uint64_t lastFrame{ 0 }; // 最後に書いた・Touch した(= GPU へ渡した)フレーム番号
			bool used{ false };
		};

		rhi::Device& _device;
		std::vector<Slot> _slots{};
		uint32_t _current{ 0 };
		uint32_t _count{ 0 };
	};
}
