#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnCore/Math/Matrix44.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <vector>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSplineMesh, Info, All);

		[[nodiscard]] bool SplineMeshFeatureSameSamples(const std::vector<SplineMeshSample>& a, Span<const SplineMeshSample> b)
		{
			if (a.size() != b.size())
			{
				return false;
			}
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (std::memcmp(&a[i], &b[i], sizeof(SplineMeshSample)) != 0)
				{
					return false;
				}
			}
			return true;
		}

		void Normalize3(float* v)
		{
			const float len{ std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) };
			if (len > 1.0e-8f)
			{
				v[0] /= len; v[1] /= len; v[2] /= len;
			}
			else
			{
				v[0] = 0.0f; v[1] = 1.0f; v[2] = 0.0f;
			}
		}
	}

	RenderMeshData SplineMeshFeature::BuildRibbon(const Span<const SplineMeshSample> samples, const float uvTileMeters)
	{
		RenderMeshData data{};
		if (samples.size() < 2)
		{
			return data;
		}
		constexpr uint32_t kAcross{ SplineMeshSample::kAcross };
		constexpr uint32_t kAcrossSegments{ SplineMeshSample::kAcrossSegments };
		const uint32_t sections{ static_cast<uint32_t>(samples.size()) };
		const float invTile{ uvTileMeters > 1.0e-4f ? 1.0f / uvTileMeters : 1.0f };
		data.vertices.resize(static_cast<size_t>(sections) * kAcross);
		data.indices.reserve(static_cast<size_t>(sections - 1) * kAcrossSegments * 6);
		float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
		float boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		// 位置・uv・接線(進行方向)。
		for (uint32_t s = 0; s < sections; ++s)
		{
			const SplineMeshSample& sample{ samples[s] };
			float fx{ sample.dir.GetX() }, fz{ sample.dir.GetZ() };
			float len{ std::sqrt(fx * fx + fz * fz) };
			if (len < 1.0e-6f)
			{
				if (s > 0)
				{
					const StaticMeshVertex& prev{ data.vertices[static_cast<size_t>(s - 1) * kAcross] };
					fx = prev.tangent[0];
					fz = prev.tangent[2];
				}
				else
				{
					fx = 1.0f;
					fz = 0.0f;
				}
				len = std::sqrt(fx * fx + fz * fz);
				if (len < 1.0e-6f) { fx = 1.0f; fz = 0.0f; len = 1.0f; }
			}
			fx /= len;
			fz /= len;
			const float rx{ fz }, rz{ -fx }; // right = Y × dir
			const float cx{ sample.center.GetX() }, cz{ sample.center.GetZ() };
			const float half{ (std::max)(sample.halfWidth, 0.0f) };
			for (uint32_t a = 0; a < kAcross; ++a)
			{
				const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(kAcrossSegments) };
				StaticMeshVertex& v{ data.vertices[static_cast<size_t>(s) * kAcross + a] };
				v.position[0] = cx + rx * (u * half);
				v.position[1] = sample.heights[a];
				v.position[2] = cz + rz * (u * half);
				v.uv[0] = (u + 1.0f) * 0.5f;
				v.uv[1] = sample.distance * invTile;
				v.tangent[0] = fx;
				v.tangent[1] = 0.0f;
				v.tangent[2] = fz;
				v.tangent[3] = 1.0f;
				for (int k = 0; k < 3; ++k)
				{
					boundsMin[k] = (std::min)(boundsMin[k], v.position[k]);
					boundsMax[k] = (std::max)(boundsMax[k], v.position[k]);
				}
			}
		}
		// 法線 = (進行方向の差分) × (幅方向の差分)。端は片側差分。表 = +Y 側になるよう符号を揃える。
		for (uint32_t s = 0; s < sections; ++s)
		{
			for (uint32_t a = 0; a < kAcross; ++a)
			{
				const auto at{ [&](const uint32_t ss, const uint32_t aa) -> const float* {
					return data.vertices[static_cast<size_t>(ss) * kAcross + aa].position; } };
				const uint32_t s0{ s > 0 ? s - 1 : s }, s1{ s + 1 < sections ? s + 1 : s };
				const uint32_t a0{ a > 0 ? a - 1 : a }, a1{ a + 1 < kAcross ? a + 1 : a };
				const float* pa{ at(s1, a) };
				const float* pb{ at(s0, a) };
				const float* pc{ at(s, a1) };
				const float* pd{ at(s, a0) };
				const float along[3]{ pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2] };
				const float across[3]{ pc[0] - pd[0], pc[1] - pd[1], pc[2] - pd[2] };
				// n = across × along(右 × 進行 = +Y。右 = Y × 進行なので (Y×d)×d = −Y… 符号は最後に +Y 側へ揃える)
				float n[3]{
					across[1] * along[2] - across[2] * along[1],
					across[2] * along[0] - across[0] * along[2],
					across[0] * along[1] - across[1] * along[0] };
				if (n[1] < 0.0f) { n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2]; }
				Normalize3(n);
				StaticMeshVertex& v{ data.vertices[static_cast<size_t>(s) * kAcross + a] };
				v.normal[0] = n[0];
				v.normal[1] = n[1];
				v.normal[2] = n[2];
			}
		}
		for (uint32_t s = 0; s + 1 < sections; ++s)
		{
			for (uint32_t a = 0; a < kAcrossSegments; ++a)
			{
				const uint32_t i0{ s * kAcross + a };
				const uint32_t i1{ i0 + 1 };
				const uint32_t i2{ i0 + kAcross };
				const uint32_t i3{ i2 + 1 };
				data.indices.push_back(i0);
				data.indices.push_back(i2);
				data.indices.push_back(i3);
				data.indices.push_back(i0);
				data.indices.push_back(i3);
				data.indices.push_back(i1);
			}
		}
		for (int k = 0; k < 3; ++k)
		{
			if (boundsMax[k] - boundsMin[k] < 0.01f)
			{
				boundsMin[k] -= 0.5f;
				boundsMax[k] += 0.5f;
			}
		}
		data.boundsMin = Vector3f{ boundsMin[0], boundsMin[1], boundsMin[2] };
		data.boundsMax = Vector3f{ boundsMax[0], boundsMax[1], boundsMax[2] };
		StaticMeshSubMesh subMesh{};
		subMesh.firstIndex = 0;
		subMesh.indexCount = static_cast<uint32_t>(data.indices.size());
		subMesh.materialSlot = 0;
		data.subMeshes.push_back(subMesh);
		return data;
	}

	SplineMeshFeature::SplineMeshFeature(rhi::Device& device, GpuUploadManager& uploads, MeshFeature& meshFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _meshFeature{ meshFeature }
	{
	}

	SplineMeshFeature::~SplineMeshFeature()
	{
		for (SplineMeshInstance& instance : _instances)
		{
			ReleaseMesh(instance);
		}
	}

	SplineMeshHandle SplineMeshFeature::Acquire(const Span<const SplineMeshSample> samples, const float uvTileMeters,
		const MeshMaterialBinding& material, const uint32_t pickingId)
	{
		SplineMeshInstance instance{};
		instance.samples.assign(samples.begin(), samples.end());
		instance.uvTileMeters = uvTileMeters;
		instance.material = material;
		instance.pickingId = pickingId;
		const SplineMeshHandle handle{ _instances.emplace(std::move(instance)) };
		if (SplineMeshInstance* stored{ _instances.get(handle) })
		{
			RebuildMesh(*stored);
		}
		return handle;
	}

	void SplineMeshFeature::SetRibbon(const SplineMeshHandle handle, const Span<const SplineMeshSample> samples, const float uvTileMeters)
	{
		SplineMeshInstance* instance{ _instances.get(handle) };
		if (instance == nullptr || (instance->uvTileMeters == uvTileMeters && SplineMeshFeatureSameSamples(instance->samples, samples)))
		{
			return;
		}
		instance->samples.assign(samples.begin(), samples.end());
		instance->uvTileMeters = uvTileMeters;
		RebuildMesh(*instance);
	}

	void SplineMeshFeature::SetMaterial(const SplineMeshHandle handle, const MeshMaterialBinding& material)
	{
		SplineMeshInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return;
		}
		instance->material = material;
		if (instance->resourceValid && _meshFeature.TryGetInstance(instance->mesh) != nullptr)
		{
			_meshFeature.SetMesh(instance->mesh, instance->resource, std::vector<MeshMaterialBinding>{ material });
		}
	}

	void SplineMeshFeature::SetSelected(const SplineMeshHandle handle, const bool selected)
	{
		if (SplineMeshInstance* instance{ _instances.get(handle) })
		{
			instance->selected = selected;
			_meshFeature.SetSelected(instance->mesh, selected);
		}
	}

	void SplineMeshFeature::Release(const SplineMeshHandle handle)
	{
		if (SplineMeshInstance* instance{ _instances.get(handle) })
		{
			ReleaseMesh(*instance);
			_instances.erase(handle);
		}
	}

	void SplineMeshFeature::ReleaseMesh(SplineMeshInstance& instance)
	{
		_meshFeature.ReleaseMesh(instance.mesh);
		instance.mesh = MeshHandle{};
		if (instance.resourceValid)
		{
			instance.resource.Destroy(_device);
			instance.resourceValid = false;
		}
	}

	void SplineMeshFeature::RebuildMesh(SplineMeshInstance& instance)
	{
		ReleaseMesh(instance);
		const RenderMeshData data{ BuildRibbon(Span<const SplineMeshSample>{ instance.samples.data(), instance.samples.size() }, instance.uvTileMeters) };
		if (data.vertices.empty() || data.indices.empty())
		{
			return;
		}
		instance.resource = StaticMeshRenderResource::Create(_device, _uploads, data, u8"SplineMeshRibbon");
		instance.resourceValid = instance.resource.IsValid();
		if (!instance.resourceValid)
		{
			ZEN_LOG(LogSplineMesh, Warning, u8"帯メッシュの GPU 資源を作れませんでした(sections={Count})", static_cast<uint32_t>(instance.samples.size()));
			return;
		}
		instance.mesh = _meshFeature.AcquireMesh(instance.resource, std::vector<MeshMaterialBinding>{ instance.material }, Matrix44f::Identity);
		_meshFeature.SetPickingId(instance.mesh, instance.pickingId);
		_meshFeature.SetSelected(instance.mesh, instance.selected);
	}
}
