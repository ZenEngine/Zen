#include <ZnMesh/MeshAttributeSet.h>

#include <ZnCore/AssertionMacros.h>
#include <cstring>

namespace zen
{
    void MeshAttributeSet::Clear()
    {
        _channels.clear();
        _elementCount = 0;
        _reservedCapacity = 0;
    }

    void MeshAttributeSet::Reserve(size_t elementCapacity)
    {
        if (_reservedCapacity < elementCapacity)
            _reservedCapacity = elementCapacity;
        for (Channel& channel : _channels)
        {
            if (channel.HasStorage())
            {
                channel.values.reserve(elementCapacity * channel.Stride());
                channel.written.reserve(elementCapacity);
            }
        }
    }

    void MeshAttributeSet::Resize(size_t elementCount)
    {
        _elementCount = elementCount;
        for (Channel& channel : _channels)
        {
            if (channel.HasStorage())
            {
                channel.values.resize(elementCount * channel.Stride());
                channel.written.resize(elementCount, 0);
            }
        }
    }

    void MeshAttributeSet::PushDefault()
    {
        ++_elementCount;
        for (Channel& channel : _channels)
        {
            if (channel.HasStorage())
            {
                channel.values.resize(channel.values.size() + channel.Stride());
                channel.written.push_back(0);
            }
        }
    }

    uint32_t MeshAttributeSet::Add(StringView name, MeshAttributeType type)
    {
        if (MeshAttributeTypeSize(type) == 0)
            return kInvalidMeshElementIndex;

        const uint32_t existing = Find(name);
        if (existing != kInvalidMeshElementIndex)
            return _channels[existing].type == type ? existing : kInvalidMeshElementIndex;

        ZEN_EXPECTS(_channels.size() < kInvalidMeshElementIndex);
        Channel& channel = _channels.emplace_back();
        channel.name = name;
        channel.type = type;
        return static_cast<uint32_t>(_channels.size() - 1);
    }

    uint32_t MeshAttributeSet::Find(StringView name) const noexcept
    {
        for (size_t i = 0; i < _channels.size(); ++i)
        {
            if (_channels[i].name == name)
                return static_cast<uint32_t>(i);
        }
        return kInvalidMeshElementIndex;
    }

    void MeshAttributeSet::EnsureStorage(Channel& channel)
    {
        if (channel.HasStorage())
        {
            if (channel.written.size() != _elementCount)
            {
                channel.values.resize(_elementCount * channel.Stride());
                channel.written.resize(_elementCount, 0);
            }
            return;
        }
        if (_reservedCapacity > 0)
        {
            channel.values.reserve(_reservedCapacity * channel.Stride());
            channel.written.reserve(_reservedCapacity);
        }
        channel.values.resize(_elementCount * channel.Stride());
        channel.written.resize(_elementCount, 0);
    }

    void MeshAttributeSet::SetRaw(uint32_t channelIndex, size_t element, const void* value)
    {
        ZEN_EXPECTS(channelIndex < _channels.size());
        ZEN_EXPECTS(element < _elementCount);
        Channel& channel = _channels[channelIndex];
        EnsureStorage(channel);
        const uint32_t stride = channel.Stride();
        std::memcpy(channel.values.data() + element * stride, value, stride);
        channel.written[element] = 1;
    }

    bool MeshAttributeSet::Has(uint32_t channelIndex, size_t element) const noexcept
    {
        if (channelIndex >= _channels.size() || element >= _elementCount)
            return false;
        const Channel& channel = _channels[channelIndex];
        return channel.HasStorage() && channel.written[element] != 0;
    }

    const void* MeshAttributeSet::GetRaw(uint32_t channelIndex, size_t element) const noexcept
    {
        ZEN_EXPECTS(Has(channelIndex, element));
        const Channel& channel = _channels[channelIndex];
        return channel.values.data() + element * channel.Stride();
    }

    void MeshAttributeSet::AssignRaw(uint32_t channelIndex, zen::Span<const std::byte> values, zen::Span<const uint8_t> written)
    {
        ZEN_EXPECTS(channelIndex < _channels.size());
        Channel& channel = _channels[channelIndex];
        ZEN_EXPECTS(values.size() == written.size() * channel.Stride());
        ZEN_EXPECTS(written.empty() || written.size() == _elementCount);
        channel.values.assign(values.begin(), values.end());
        channel.written.assign(written.begin(), written.end());
    }
}
