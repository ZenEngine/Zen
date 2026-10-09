#include <ZnRenderer/DecalFeature.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// desc → GPU レコード(basis はローカル軸のワールド表現。sortOrder は CPU ソートで消費済み)。
		[[nodiscard]] GpuDecal BuildGpuRecord(const DecalDesc& desc)
		{
			const Vector3f right{ desc.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
			const Vector3f up{ desc.rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
			const Vector3f forward{ desc.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };

			GpuDecal record{};
			record.position[0] = desc.position.GetX();
			record.position[1] = desc.position.GetY();
			record.position[2] = desc.position.GetZ();
			record.opacity = desc.opacity;
			record.basisRight[0] = right.GetX();
			record.basisRight[1] = right.GetY();
			record.basisRight[2] = right.GetZ();
			record.invEdgeFade = 1.0f / (std::max)(desc.edgeFade, 0.01f);
			record.basisUp[0] = up.GetX();
			record.basisUp[1] = up.GetY();
			record.basisUp[2] = up.GetZ();
			record.cosAngleStart = std::cos(Math::DegreesToRadians(desc.angleFadeStartDeg));
			record.basisForward[0] = forward.GetX();
			record.basisForward[1] = forward.GetY();
			record.basisForward[2] = forward.GetZ();
			record.cosAngleEnd = std::cos(Math::DegreesToRadians(desc.angleFadeEndDeg));
			record.halfExtents[0] = desc.halfExtents.GetX();
			record.halfExtents[1] = desc.halfExtents.GetY();
			record.halfExtents[2] = desc.halfExtents.GetZ();
			record.paramOffset = desc.paramOffset;
			record.tint[0] = desc.tint[0];
			record.tint[1] = desc.tint[1];
			record.tint[2] = desc.tint[2];
			record.tint[3] = desc.tint[3];
			record.instanceSeed = desc.instanceSeed;
			return record;
		}
	}

	DecalHandle DecalFeature::AcquireDecal(const DecalDesc& desc)
	{
		return _decals.emplace(DecalEntry{ desc });
	}

	void DecalFeature::UpdateDecal(const DecalHandle handle, const DecalDesc& desc)
	{
		if (DecalEntry* entry{ _decals.get(handle) })
		{
			entry->desc = desc;
		}
	}

	void DecalFeature::ReleaseDecal(const DecalHandle handle)
	{
		(void)_decals.erase(handle);
	}

	void DecalFeature::UpdateReady(const uint64_t frameIndex)
	{
		if (_readyUpdatedFrame == frameIndex + 1)
		{
			return; // 内容は view 非依存。同じフレームの 2 つ目以降の view では作り直さない
		}
		_readyUpdatedFrame = frameIndex + 1;

		// sortOrder 昇順(安定)。同じ sortOrder の中は PSO でまとめる(同じ sortOrder 同士の重なりの順は元々決まっていない
		// = 並べ替えても意味は変わらない。マテリアルの替わり目が減る = DecalPass の描画の分割が減る)。PSO の無いデカールは描かない。
		std::vector<const DecalDesc*> ordered{};
		ordered.reserve(_decals.size());
		for (const DecalEntry& entry : _decals)
		{
			if (entry.desc.outsidePipeline.IsValid() && entry.desc.insidePipeline.IsValid())
			{
				ordered.push_back(&entry.desc);
			}
		}
		std::stable_sort(ordered.begin(), ordered.end(), [](const DecalDesc* a, const DecalDesc* b)
		{
			if (a->sortOrder != b->sortOrder)
			{
				return a->sortOrder < b->sortOrder;
			}
			return a->outsidePipeline.index < b->outsidePipeline.index;
		});

		_packed.clear();
		_packedPipelines.clear();
		_packed.reserve(ordered.size());
		_packedPipelines.reserve(ordered.size());
		for (const DecalDesc* desc : ordered)
		{
			_packed.push_back(BuildGpuRecord(*desc));
			_packedPipelines.push_back(DecalPipelines{ desc->outsidePipeline, desc->insidePipeline });
		}
	}
}
