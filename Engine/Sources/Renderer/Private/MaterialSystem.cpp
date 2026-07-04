#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

namespace zen
{
	MaterialSystem::~MaterialSystem()
	{
		if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
	}

	uint32_t MaterialSystem::Register(const GpuMaterial& record)
	{
		const uint32_t materialId{ static_cast<uint32_t>(_records.size()) };
		_records.push_back(record);
		return materialId;
	}

	void MaterialSystem::Upload()
	{
		if (_records.empty())
		{
			return;
		}

		// grow-only: 容量不足のときだけ再生成(余裕を持って倍々)。容量内なら既存バッファへ memcpy するだけで
		// SRV index が安定する(毎回再生成すると、旧 index を焼き込んだ描画側が無効 descriptor を指す)。
		if (_records.size() > _capacityRecords)
		{
			if (_buffer.IsValid())
			{
				_device.DestroyBuffer(_buffer); // 遅延解放(in-flight フレームは安全)
				_buffer = {};
			}
			size_t newCapacity{ _capacityRecords == 0 ? 16 : _capacityRecords * 2 };
			while (newCapacity < _records.size())
			{
				newCapacity *= 2;
			}
			rhi::BufferDesc desc{};
			desc.sizeInBytes = newCapacity * sizeof(GpuMaterial);
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"MaterialSystemBuffer";
			_buffer = _device.CreateBuffer(desc);
			_capacityRecords = newCapacity;
		}
		std::memcpy(_device.GetMappedAddress(_buffer), _records.data(), _records.size() * sizeof(GpuMaterial));
	}

	uint32_t MaterialSystem::BufferSrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}
}
