#include "MaterialCollectionResidency.h"
#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialCollection, Info, All);
	}

	MaterialCollectionResidency::MaterialCollectionResidency(MaterialCollectionBuffer& buffer)
		: _buffer{ buffer }
	{
	}

	uint32_t MaterialCollectionResidency::Ensure(const TResourcePtr<ResMaterialParameterCollection>& collection)
	{
		const ResMaterialParameterCollection* resource{ collection.Get() };
		if (resource == nullptr || !resource->IsLoaded())
		{
			return MaterialCollectionBuffer::kInvalidRegister;
		}
		const Guid& guid{ resource->SourceGuid() };
		if (const auto it{ _entries.find(guid) }; it != _entries.end())
		{
			// 再ロード(新世代の資産)でレジスタ数が増えていたら確保し直す(旧範囲はセッション中ごみ = 固定容量なので許容)。
			Entry& entry{ it->second };
			if (entry.collection.Get() != resource)
			{
				entry.collection = collection;
				entry.syncedGeneration = 0;
				if (resource->RegisterCount() > entry.registerCount)
				{
					entry.baseRegister = _buffer.Allocate(resource->RegisterCount());
					entry.registerCount = resource->RegisterCount();
				}
				Upload(entry);
			}
			return entry.baseRegister;
		}
		Entry entry{};
		entry.collection = collection;
		entry.registerCount = resource->RegisterCount();
		entry.baseRegister = _buffer.Allocate(entry.registerCount);
		if (entry.baseRegister == MaterialCollectionBuffer::kInvalidRegister)
		{
			ZEN_LOG(LogMaterialCollection, Warning,
				u8"MaterialParameterCollection: レジスタ容量({Max} float4)を超えたため確保できません(collection={Low})",
				kMaterialCollectionMaxRegisters, guid.low);
		}
		Upload(entry);
		return _entries.emplace(guid, std::move(entry)).first->second.baseRegister;
	}

	void MaterialCollectionResidency::Sync()
	{
		for (auto& [guid, entry] : _entries)
		{
			const ResMaterialParameterCollection* resource{ entry.collection.Get() };
			if (resource != nullptr && resource->Generation() != entry.syncedGeneration)
			{
				Upload(entry);
			}
		}
	}

	void MaterialCollectionResidency::Upload(Entry& entry)
	{
		const ResMaterialParameterCollection* resource{ entry.collection.Get() };
		if (resource == nullptr || entry.baseRegister == MaterialCollectionBuffer::kInvalidRegister)
		{
			return;
		}
		_buffer.Write(entry.baseRegister, resource->Values());
		entry.syncedGeneration = resource->Generation();
	}
}
