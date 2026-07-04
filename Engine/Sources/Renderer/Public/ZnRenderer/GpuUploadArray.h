#pragma once
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstring>

namespace zen
{
	/**
	* POD レコード配列を bindless SRV で公開する Upload 常駐バッファ(旧 DeferredRenderer::SetLights の
	* grow+upload を一般化)。容量不足なら再生成して SRV を取り直す。変更時のみ Upload を呼ぶ想定
	* (保持型 feature の flush 先)。count==0 はバッファ温存で count だけ 0(シェーダはループしない)。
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
			if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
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
			if (count > _capacity)
			{
				if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
				rhi::BufferDesc desc{};
				desc.sizeInBytes = static_cast<uint64_t>(count) * sizeof(TRecord);
				desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
				desc.memory = rhi::MemoryAccess::Upload;
				_buffer = _device.CreateBuffer(desc);
				_srv = _device.GetSrvIndex(_buffer);
				_capacity = count;
			}
			std::memcpy(_device.GetMappedAddress(_buffer), records, static_cast<size_t>(count) * sizeof(TRecord));
		}

		[[nodiscard]] uint32_t Srv() const noexcept { return _srv; }
		[[nodiscard]] uint32_t Count() const noexcept { return _count; }

	private:
		rhi::Device& _device;
		rhi::BufferHandle _buffer{};
		uint32_t _srv{ rhi::InvalidBindlessIndex };
		uint32_t _count{ 0 };
		uint32_t _capacity{ 0 };
	};
}
