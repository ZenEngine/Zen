#include <ZnEngine/Assets/MaterialSystem.h>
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
		if (_buffer.IsValid())
		{
			_device.DestroyBuffer(_buffer);
			_buffer = {};
		}

		rhi::BufferDesc desc{};
		desc.sizeInBytes = _records.size() * sizeof(GpuMaterial);
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::Upload;
		desc.debugName = u8"MaterialSystemBuffer";
		_buffer = _device.CreateBuffer(desc);
		std::memcpy(_device.GetMappedAddress(_buffer), _records.data(), desc.sizeInBytes);
	}

	uint32_t MaterialSystem::BufferSrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}
}
