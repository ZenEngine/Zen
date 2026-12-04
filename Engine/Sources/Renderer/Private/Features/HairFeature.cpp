#include <ZnRenderer/HairFeature.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderView.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	HairFeature::HairFeature(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
	}

	HairFeature::~HairFeature()
	{
		for (uint32_t i{ 0 }; i < _grooms.size(); ++i)
		{
			ReleaseGroom(i + 1);
		}
	}

	rhi::BufferHandle HairFeature::Upload(const void* data, const size_t bytes, const char8_t* name)
	{
		// 不変の資産データ: GPU 専用バッファへ 1 回だけ転送する(メッシュの頂点バッファと同じ経路)。
		rhi::BufferDesc desc{};
		desc.sizeInBytes = bytes;
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		desc.debugName = name;
		const rhi::BufferHandle buffer{ _device.CreateBuffer(desc) };
		if (buffer.IsValid())
		{
			_uploads.UploadBuffer(buffer, 0, Span<const std::byte>{ static_cast<const std::byte*>(data), bytes });
		}
		return buffer;
	}

	uint32_t HairFeature::AcquireGroom(const HairGroomDesc& desc)
	{
		if (desc.points.size() < 2 || desc.strands.empty() || desc.clusters.empty())
		{
			return 0;
		}
		// 線分の数 = 最後のストランドの先頭 + (点の数 − 1)。ストランド表は線分の先頭が昇順に詰まっている約束。
		const HairStrandGpu& last{ desc.strands[desc.strands.size() - 1] };
		const uint32_t lastPointCount{ last.packed & 0xFFu };
		if (lastPointCount < 2)
		{
			return 0;
		}
		Groom groom{};
		groom.points = Upload(desc.points.data(), desc.points.size() * sizeof(HairPackedPoint), u8"HairGroomPoints");
		groom.strands = Upload(desc.strands.data(), desc.strands.size() * sizeof(HairStrandGpu), u8"HairGroomStrands");
		groom.clusters = Upload(desc.clusters.data(), desc.clusters.size() * sizeof(HairClusterBoundsGpu), u8"HairGroomClusters");
		if (!groom.points.IsValid() || !groom.strands.IsValid() || !groom.clusters.IsValid())
		{
			for (const rhi::BufferHandle buffer : { groom.points, groom.strands, groom.clusters })
			{
				if (buffer.IsValid())
				{
					_uploads.CancelPendingBuffer(buffer);
					_device.DestroyBuffer(buffer);
				}
			}
			return 0;
		}
		// 密度ボリューム(中身は HairShadow ノードが最初に使うフレームに作る)。
		rhi::TextureCreateDesc densityDesc{};
		densityDesc.width = kDensityResolution;
		densityDesc.height = kDensityResolution;
		densityDesc.depthOrArraySize = static_cast<uint16_t>(kDensityResolution);
		densityDesc.dimension = rhi::TextureDimension::Texture3D;
		densityDesc.format = rhi::TextureFormat::R16_Float;
		densityDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		densityDesc.debugName = u8"HairGroomDensity";
		groom.density = _device.CreateTexture(densityDesc);
		groom.alive = true;
		groom.pointCount = static_cast<uint32_t>(desc.points.size());
		groom.strandCount = static_cast<uint32_t>(desc.strands.size());
		groom.segmentCount = last.segmentOffset + lastPointCount - 1;
		groom.maxRadius = desc.maxRadius;
		for (uint32_t axis{ 0 }; axis < 3; ++axis)
		{
			groom.boundsMin[axis] = desc.clusters[0].boundsMin[axis];
			groom.boundsMax[axis] = desc.clusters[0].boundsMax[axis];
			for (const HairClusterBoundsGpu& cluster : desc.clusters)
			{
				groom.boundsMin[axis] = (std::min)(groom.boundsMin[axis], cluster.boundsMin[axis]);
				groom.boundsMax[axis] = (std::max)(groom.boundsMax[axis], cluster.boundsMax[axis]);
			}
		}
		++_groomCount;
		for (uint32_t i{ 0 }; i < _grooms.size(); ++i)
		{
			if (!_grooms[i].alive)
			{
				_grooms[i] = groom;
				return i + 1;
			}
		}
		_grooms.push_back(groom);
		return static_cast<uint32_t>(_grooms.size());
	}

	void HairFeature::ReleaseGroom(const uint32_t groom)
	{
		if (groom == 0 || groom > _grooms.size() || !_grooms[groom - 1].alive)
		{
			return;
		}
		Groom& entry{ _grooms[groom - 1] };
		// 作った同じフレームで手放すと転送がまだ流れていない: 先に取り消す(Flush が破棄済みのハンドルへコピーしない)。
		for (const rhi::BufferHandle buffer : { entry.points, entry.strands, entry.clusters })
		{
			_uploads.CancelPendingBuffer(buffer);
			_device.DestroyBuffer(buffer); // デバイスが GPU 完了まで遅延破棄する
		}
		if (entry.density.IsValid())
		{
			_device.DestroyTexture(entry.density);
		}
		entry = Groom{};
		--_groomCount;
	}

	uint32_t HairFeature::AcquireInstance(const uint32_t groom, const HairInstanceDesc& desc)
	{
		if (groom == 0 || groom > _grooms.size() || !_grooms[groom - 1].alive)
		{
			return 0;
		}
		Instance instance{};
		instance.alive = true;
		instance.groom = groom;
		instance.desc = desc;
		instance.prevLocalToWorld = desc.localToWorld; // 最初のフレームは動いていない扱い
		++_instanceCount;
		for (uint32_t i{ 0 }; i < _instances.size(); ++i)
		{
			if (!_instances[i].alive)
			{
				_instances[i] = instance;
				return i + 1;
			}
		}
		_instances.push_back(instance);
		return static_cast<uint32_t>(_instances.size());
	}

	void HairFeature::UpdateInstance(const uint32_t instance, const HairInstanceDesc& desc)
	{
		if (instance == 0 || instance > _instances.size() || !_instances[instance - 1].alive)
		{
			return;
		}
		_instances[instance - 1].desc = desc;
	}

	void HairFeature::ReleaseInstance(const uint32_t instance)
	{
		if (instance == 0 || instance > _instances.size() || !_instances[instance - 1].alive)
		{
			return;
		}
		_instances[instance - 1] = Instance{};
		--_instanceCount;
	}

	void HairFeature::CollectInstances(std::vector<HairInstanceView>& out) const
	{
		for (uint32_t i{ 0 }; i < _instances.size(); ++i)
		{
			const Instance& instance{ _instances[i] };
			if (!instance.alive || instance.groom == 0 || instance.groom > _grooms.size())
			{
				continue;
			}
			const Groom& groom{ _grooms[instance.groom - 1] };
			if (!groom.alive)
			{
				continue;
			}
			HairInstanceView view{};
			view.handle = i + 1;
			view.groom = instance.groom;
			view.points = groom.points;
			view.strands = groom.strands;
			view.clusters = groom.clusters;
			view.pointCount = groom.pointCount;
			view.strandCount = groom.strandCount;
			view.segmentCount = groom.segmentCount;
			view.maxRadius = groom.maxRadius;
			view.density = groom.density;
			view.densityBuilt = groom.densityBuilt;
			for (uint32_t axis{ 0 }; axis < 3; ++axis)
			{
				view.boundsMin[axis] = groom.boundsMin[axis];
				view.boundsMax[axis] = groom.boundsMax[axis];
			}
			view.desc = instance.desc;
			view.prevLocalToWorld = instance.prevLocalToWorld;
			out.push_back(view);
		}
	}

	void HairFeature::MarkDensityBuilt(const uint32_t groom)
	{
		if (groom != 0 && groom <= _grooms.size() && _grooms[groom - 1].alive)
		{
			_grooms[groom - 1].densityBuilt = true;
		}
	}

	void HairFeature::EndFrame()
	{
		for (Instance& instance : _instances)
		{
			instance.prevLocalToWorld = instance.desc.localToWorld;
		}
	}

	void ComputeHairInstanceBoundingSphere(const HairInstanceView& instance, Vector3f& centerWs, float& radiusWs)
	{
		const Vector4f center{ instance.desc.localToWorld * Vector4f{
			(instance.boundsMin[0] + instance.boundsMax[0]) * 0.5f,
			(instance.boundsMin[1] + instance.boundsMax[1]) * 0.5f,
			(instance.boundsMin[2] + instance.boundsMax[2]) * 0.5f, 1.0f } };
		float halfDiagonalSq{ 0.0f };
		for (uint32_t axis{ 0 }; axis < 3; ++axis)
		{
			const float half{ (instance.boundsMax[axis] - instance.boundsMin[axis]) * 0.5f };
			halfDiagonalSq += half * half;
		}
		float maxScaleSq{ 0.0f };
		for (int32_t column{ 0 }; column < 3; ++column)
		{
			const Vector4f axis{ instance.desc.localToWorld.GetColumn(column) };
			maxScaleSq = (std::max)(maxScaleSq, axis.GetX() * axis.GetX() + axis.GetY() * axis.GetY() + axis.GetZ() * axis.GetZ());
		}
		centerWs = Vector3f{ center.GetX(), center.GetY(), center.GetZ() };
		radiusWs = std::sqrt(halfDiagonalSq * maxScaleSq);
	}

	namespace
	{
		/** 境界球の視点に一番近い点までの距離と、視点距離 1 での画素/単位。 */
		void NearestDistanceAndScale(const RenderView& view, const HairInstanceView& instance, float& nearest, float& pixelsPerUnitAtOne, float& radius)
		{
			Vector3f center{};
			ComputeHairInstanceBoundingSphere(instance, center, radius);
			const Vector3f camera{ view.GetCameraPosition() };
			const float dx{ center.GetX() - camera.GetX() };
			const float dy{ center.GetY() - camera.GetY() };
			const float dz{ center.GetZ() - camera.GetZ() };
			nearest = std::sqrt(dx * dx + dy * dy + dz * dz) - radius;
			pixelsPerUnitAtOne = std::abs(view.GetViewToClip().GetColumn(1).GetY()) * static_cast<float>(view.GetHeight()) * 0.5f;
		}
	}

	float HairInstanceProjectedDiameter(const RenderView& view, const HairInstanceView& instance)
	{
		float nearest{}, pixelsPerUnitAtOne{}, radius{};
		NearestDistanceAndScale(view, instance, nearest, pixelsPerUnitAtOne, radius);
		return nearest <= 1.0e-4f ? 3.0e38f : 2.0f * radius * pixelsPerUnitAtOne / nearest;
	}

	float HairInstanceMaxProjectedWidth(const RenderView& view, const HairInstanceView& instance)
	{
		float nearest{}, pixelsPerUnitAtOne{}, radius{};
		NearestDistanceAndScale(view, instance, nearest, pixelsPerUnitAtOne, radius);
		const float diameter{ 2.0f * instance.maxRadius * instance.desc.widthScale };
		return nearest <= 1.0e-4f ? 3.0e38f : diameter * pixelsPerUnitAtOne / nearest;
	}
}
