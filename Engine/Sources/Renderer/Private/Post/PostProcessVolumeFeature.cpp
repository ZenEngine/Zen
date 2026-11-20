#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnCore/Math/Vector4.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	float ComputePostProcessVolumeSpatialWeight(const PostProcessVolumeDesc& volume, const Vector3f& worldPosition) noexcept
	{
		if (volume.global)
		{
			return 1.0f;
		}
		// 局所座標(回転・平行移動を外した空間。寸法は world m のまま)。
		const Vector4f local4{ volume.worldToLocal * Vector4f{ worldPosition.GetX(), worldPosition.GetY(), worldPosition.GetZ(), 1.0f } };
		const Vector3f local{ local4.GetX(), local4.GetY(), local4.GetZ() };
		float distance{ 0.0f }; // 表面までの外側距離(内側 = 0)
		if (volume.shape == PostProcessVolumeShape::Sphere)
		{
			const float radius{ (std::max)(volume.halfExtents.GetX(), 0.0f) };
			distance = (std::max)(local.Length() - radius, 0.0f);
		}
		else
		{
			// 箱の外側距離 = 各軸のはみ出し量のユークリッド距離(角では対角距離になる)。
			const float dx{ (std::max)(std::abs(local.GetX()) - volume.halfExtents.GetX(), 0.0f) };
			const float dy{ (std::max)(std::abs(local.GetY()) - volume.halfExtents.GetY(), 0.0f) };
			const float dz{ (std::max)(std::abs(local.GetZ()) - volume.halfExtents.GetZ(), 0.0f) };
			distance = std::sqrt(dx * dx + dy * dy + dz * dz);
		}
		if (distance <= 0.0f)
		{
			return 1.0f;
		}
		if (volume.blendDistance <= 0.0f)
		{
			return 0.0f;
		}
		const float t{ std::clamp(1.0f - distance / volume.blendDistance, 0.0f, 1.0f) };
		return t * t * (3.0f - 2.0f * t); // smoothstep
	}

	PostProcessEntityRecord& PostProcessVolumeFeature::GetOrCreate(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it != _records.end())
		{
			return it->second;
		}
		PostProcessEntityRecord& record{ _records[entityRaw] };
		record.entityRaw = entityRaw;
		record.layer.Reset();
		return record;
	}

	void PostProcessVolumeFeature::DropIfEmpty(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it != _records.end() && !it->second.hasVolume && !it->second.hasCamera && it->second.effectCount == 0)
		{
			_records.erase(it);
			RebuildVolumeList();
		}
	}

	void PostProcessVolumeFeature::RebuildVolumeList()
	{
		_volumes.clear();
		for (const auto& [entityRaw, record] : _records)
		{
			if (record.hasVolume)
			{
				_volumes.push_back(&record);
			}
		}
	}

	void PostProcessVolumeFeature::UpsertVolume(const uint64_t entityRaw, const PostProcessVolumeDesc& desc)
	{
		PostProcessEntityRecord& record{ GetOrCreate(entityRaw) };
		const bool wasVolume{ record.hasVolume };
		record.hasVolume = true;
		record.volume = desc;
		if (!wasVolume)
		{
			RebuildVolumeList();
		}
	}

	void PostProcessVolumeFeature::RemoveVolume(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it == _records.end() || !it->second.hasVolume)
		{
			return;
		}
		it->second.hasVolume = false;
		RebuildVolumeList();
		DropIfEmpty(entityRaw);
	}

	void PostProcessVolumeFeature::UpsertCamera(const uint64_t entityRaw, const float weight)
	{
		PostProcessEntityRecord& record{ GetOrCreate(entityRaw) };
		record.hasCamera = true;
		record.cameraWeight = weight;
	}

	void PostProcessVolumeFeature::RemoveCamera(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it == _records.end() || !it->second.hasCamera)
		{
			return;
		}
		it->second.hasCamera = false;
		DropIfEmpty(entityRaw);
	}

	PostProcessSnapshot& PostProcessVolumeFeature::LayerFor(const uint64_t entityRaw)
	{
		return GetOrCreate(entityRaw).layer;
	}

	void PostProcessVolumeFeature::SetEffectLayer(const uint64_t entityRaw, const PostProcessSnapshot& layer)
	{
		PostProcessEntityRecord& record{ GetOrCreate(entityRaw) };
		record.layer.CopyFrom(layer);
		record.effectCount = 1; // 数そのものは結線層が持つ。ここは「Effect がある」だけを覚える
	}

	void PostProcessVolumeFeature::RemoveEffectLayer(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it == _records.end() || it->second.effectCount == 0)
		{
			return;
		}
		it->second.layer.Reset();
		it->second.effectCount = 0;
		DropIfEmpty(entityRaw);
	}

	void PostProcessVolumeFeature::AddEffectRef(const uint64_t entityRaw)
	{
		++GetOrCreate(entityRaw).effectCount;
	}

	void PostProcessVolumeFeature::ReleaseEffectRef(const uint64_t entityRaw)
	{
		const auto it{ _records.find(entityRaw) };
		if (it == _records.end() || it->second.effectCount == 0)
		{
			return;
		}
		--it->second.effectCount;
		DropIfEmpty(entityRaw);
	}

	void PostProcessVolumeFeature::Clear()
	{
		_records.clear();
		_volumes.clear();
	}

	const PostProcessEntityRecord* PostProcessVolumeFeature::Find(const uint64_t entityRaw) const noexcept
	{
		const auto it{ _records.find(entityRaw) };
		return it != _records.end() ? &it->second : nullptr;
	}
}
