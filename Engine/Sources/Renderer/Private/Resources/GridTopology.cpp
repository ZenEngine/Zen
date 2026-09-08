#include "GridTopology.h"
#include <cmath>

namespace zen
{
	RenderMeshData BuildGridTopology(const float spacing, const float minH, const float maxH, const float xzPad,
		const uint32_t patchesPerSide)
	{
		RenderMeshData data{};
		const uint32_t meshletCount{ patchesPerSide * patchesPerSide };
		const uint32_t vertexCount{ meshletCount * 81 };
		const float sizeMeters{ spacing * static_cast<float>(patchesPerSide * 8) };
		data.vertices.resize(vertexCount);
		data.boundsMin = Vector3f{ -xzPad, minH, -xzPad };
		data.boundsMax = Vector3f{ sizeMeters + xzPad, maxH, sizeMeters + xzPad };

		constexpr uint32_t n{ kTerrainRenderPatchVerticesSide }; // 9
		data.meshlets.reserve(meshletCount);
		data.meshletVertices.reserve(vertexCount);
		data.meshletTriangles.reserve(static_cast<size_t>(meshletCount) * 128);
		data.indices.reserve(static_cast<size_t>(meshletCount) * 128 * 3);
		const float patchMeters{ spacing * 8.0f };
		const float yCenter{ 0.5f * (minH + maxH) };
		const float yHalf{ 0.5f * (maxH - minH) };
		for (uint32_t pz = 0; pz < patchesPerSide; ++pz)
		{
			for (uint32_t px = 0; px < patchesPerSide; ++px)
			{
				const uint32_t patch{ pz * patchesPerSide + px };
				const uint32_t vertexBase{ patch * 81 };
				StaticMeshMeshlet meshlet{};
				meshlet.center[0] = (static_cast<float>(px) + 0.5f) * patchMeters;
				meshlet.center[1] = yCenter;
				meshlet.center[2] = (static_cast<float>(pz) + 0.5f) * patchMeters;
				const float halfXz{ 0.5f * patchMeters + xzPad };
				meshlet.radius = std::sqrt(2.0f * halfXz * halfXz + yHalf * yHalf);
				meshlet.coneAxisCutoff = 127u << 24; // 常に可視(cone 無効)
				meshlet.vertexOffset = vertexBase;
				meshlet.triangleOffset = patch * 128;
				meshlet.counts = 81u | (128u << 8) | (0u << 16);
				data.meshlets.push_back(meshlet);
				for (uint32_t v = 0; v < 81; ++v)
				{
					data.meshletVertices.push_back(vertexBase + v);
				}
				for (uint32_t qz = 0; qz < 8; ++qz)
				{
					for (uint32_t qx = 0; qx < 8; ++qx)
					{
						const uint32_t i0{ qz * n + qx };
						const uint32_t i1{ i0 + 1 };
						const uint32_t i2{ i0 + n };
						const uint32_t i3{ i2 + 1 };
						// 右手系・+Y 法線(反時計回り)。x 右・z 奥のとき (i0, i2, i3) / (i0, i3, i1)。
						// 対角は i0(x,z)→i3(x+1,z+1)。Jolt HeightFieldShape の quad 分割と同じ対角
						// (PhysicsWorldTest.HeightFieldQuadDiagonalMatchesRenderGrid で固定)。
						data.meshletTriangles.push_back(i0 | (i2 << 8) | (i3 << 16));
						data.meshletTriangles.push_back(i0 | (i3 << 8) | (i1 << 16));
						data.indices.push_back(vertexBase + i0);
						data.indices.push_back(vertexBase + i2);
						data.indices.push_back(vertexBase + i3);
						data.indices.push_back(vertexBase + i0);
						data.indices.push_back(vertexBase + i3);
						data.indices.push_back(vertexBase + i1);
					}
				}
			}
		}
		StaticMeshSubMesh subMesh{};
		subMesh.firstIndex = 0;
		subMesh.indexCount = static_cast<uint32_t>(data.indices.size());
		subMesh.materialSlot = 0;
		data.subMeshes.push_back(subMesh);
		StaticMeshMeshletLod lod0{};
		lod0.meshletOffset = 0;
		lod0.meshletCount = meshletCount;
		lod0.error = 0.0f;
		data.meshletLods.push_back(lod0); // 1 段のみ = v2 経路が常に全 meshlet を予約する
		return data;
	}
}
