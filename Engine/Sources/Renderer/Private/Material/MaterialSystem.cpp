#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace zen
{
	MaterialSystem::~MaterialSystem()
	{
		if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
	}

	uint32_t MaterialSystem::RegisterBlock(Span<const std::byte> block)
	{
		// 各ブロックは 16B 境界へ揃える(Load<T> のアライメント要求と、将来の部分更新の単位)。
		const size_t aligned{ (_blob.size() + 15) & ~size_t{ 15 } };
		_blob.resize(aligned);

		const uint32_t offset{ static_cast<uint32_t>(_blob.size()) };
		_blob.insert(_blob.end(), block.begin(), block.end());
		return offset;
	}

	uint32_t MaterialSystem::Register(const GpuMaterial& record)
	{
		return RegisterBlock(Span<const std::byte>{ reinterpret_cast<const std::byte*>(&record), sizeof(record) });
	}

	void MaterialSystem::Upload()
	{
		if (_blob.empty())
		{
			return;
		}

		// grow-only: 容量不足のときだけ再生成(余裕を持って倍々)。容量内なら既存バッファへ memcpy するだけで
		// SRV index が安定する(毎回再生成すると、旧 index を焼き込んだ描画側が無効 descriptor を指す)。
		if (_blob.size() > _capacityBytes)
		{
			if (_buffer.IsValid())
			{
				_device.DestroyBuffer(_buffer); // 遅延解放(in-flight フレームは安全)
				_buffer = {};
			}
			size_t newCapacity{ _capacityBytes == 0 ? 1024 : _capacityBytes * 2 };
			while (newCapacity < _blob.size())
			{
				newCapacity *= 2;
			}
			rhi::BufferDesc desc{};
			desc.sizeInBytes = newCapacity;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"MaterialSystemBuffer";
			_buffer = _device.CreateBuffer(desc);
			_capacityBytes = newCapacity;
		}
		std::memcpy(_device.GetMappedAddress(_buffer), _blob.data(), _blob.size());
	}

	uint32_t MaterialSystem::BufferSrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}
}
