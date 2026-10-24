#pragma once
// メッシュレットの境界(球・コーン・LOD 球・インスタンス球)が **GPU が描く形**(量子化 → 復号した頂点)を覆うことの検査。
// cook の合成メッシュのテストと、cook 済み実アセットの監査で共有する(Docs/Design/MeshletRevision.md A1)。
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen::test
{
	struct MeshletBoundsAudit final
	{
		uint32_t verticesOutsideSphere{ 0 };   // クラスタ球の外にある描く頂点
		uint32_t coneCulledFrontFacing{ 0 };   // 実行時のコーン判定が捨てるのに、表を向く三角形がある(カメラ, クラスタ)の組
		uint32_t coneActiveClusters{ 0 };      // コーンが有効(cutoff < 127)なクラスタ
		uint32_t lodSpheresNotNested{ 0 };     // グループ球が member の LOD 球を含まない
		uint32_t lodSharedValueMismatch{ 0 };  // member の parent 球 / generated の LOD 球がグループ球とビット一致しない
		uint32_t verticesOutsideInstanceSphere{ 0 };
		double maxSphereExcess{ 0.0 };         // 球の外へ出た最大距離(m)
		double maxDrawnDeviation{ 0.0 };       // |描く位置 - fp32 の位置| の最大
		float quantizationSlack{ 0.0f };
	};

	/** mesh の全頂点の「描く位置」(xyz × 頂点数)。 */
	[[nodiscard]] inline std::vector<float> DrawnPositionsOf(const RenderMeshData& mesh, MeshVertexQuantization* outQuant = nullptr)
	{
		const float quantMin[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
		const float quantMax[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(quantMin, quantMax) };
		std::vector<float> drawn(mesh.vertices.size() * 3);
		for (size_t i = 0; i < mesh.vertices.size(); ++i)
		{
			// 実際の 16B パックを通す(位置部だけの関数ではなく、頂点バッファへ書く経路そのもの)。
			std::byte packed[kPackedMeshVertexStride];
			PackMeshVertex(mesh.vertices[i], quant, packed);
			int16_t s[3];
			std::memcpy(s, packed, sizeof(s));
			DecodeMeshVertexPosition(s, quant, &drawn[i * 3]);
		}
		if (outQuant != nullptr)
		{
			*outQuant = quant;
		}
		return drawn;
	}

	[[nodiscard]] inline MeshletBoundsAudit AuditMeshletBounds(const RenderMeshData& mesh)
	{
		MeshletBoundsAudit audit{};
		MeshVertexQuantization quant{};
		const std::vector<float> drawn{ DrawnPositionsOf(mesh, &quant) };
		const auto drawnAt{ [&](const uint32_t vertex) { return &drawn[static_cast<size_t>(vertex) * 3]; } };

		// 単位球面上の方向(フィボナッチ格子)。コーン判定を掛けるカメラの方向。
		constexpr uint32_t kDirections{ 96 };
		double directions[kDirections][3];
		for (uint32_t i = 0; i < kDirections; ++i)
		{
			const double y{ 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(kDirections) };
			const double r{ std::sqrt(1.0 - y * y) };
			const double phi{ static_cast<double>(i) * 2.399963229728653 }; // 黄金角
			directions[i][0] = r * std::cos(phi);
			directions[i][1] = y;
			directions[i][2] = r * std::sin(phi);
		}

		for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
		{
			const uint32_t vertexCount{ meshlet.counts & 0xFFu };
			const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
			const double center[3]{ meshlet.center[0], meshlet.center[1], meshlet.center[2] };
			const double radius{ meshlet.radius };

			// 球: 描く頂点がすべて内側(余白なし。実行時の判定に余白が無いため)。
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				const float* const p{ drawnAt(mesh.meshletVertices[meshlet.vertexOffset + v]) };
				const double dx{ p[0] - center[0] }, dy{ p[1] - center[1] }, dz{ p[2] - center[2] };
				const double distance{ std::sqrt(dx * dx + dy * dy + dz * dz) };
				if (distance > radius)
				{
					++audit.verticesOutsideSphere;
					audit.maxSphereExcess = (std::max)(audit.maxSphereExcess, distance - radius);
				}
			}

			// コーン: 実行時と同じ判定(MeshletCull.slang。等倍・回転なしのインスタンス)で「裏向き」と出たカメラからは、
			// 描く三角形がすべて裏向きでなければならない。
			const int32_t cutoffS8{ static_cast<int8_t>(meshlet.coneAxisCutoff >> 24) };
			if (cutoffS8 >= 127)
			{
				continue;
			}
			++audit.coneActiveClusters;
			double axis[3]{
				static_cast<double>(static_cast<int8_t>(meshlet.coneAxisCutoff & 0xFFu)) / 127.0,
				static_cast<double>(static_cast<int8_t>((meshlet.coneAxisCutoff >> 8) & 0xFFu)) / 127.0,
				static_cast<double>(static_cast<int8_t>((meshlet.coneAxisCutoff >> 16) & 0xFFu)) / 127.0 };
			const double axisLength{ std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]) };
			if (axisLength <= 0.0)
			{
				continue;
			}
			axis[0] /= axisLength;
			axis[1] /= axisLength;
			axis[2] /= axisLength;
			const double cutoff{ static_cast<double>(cutoffS8) / 127.0 };
			const double distances[]{ radius * 1.25 + 1e-3, radius * 4.0 + 0.05, radius * 60.0 + 5.0 };
			for (const double distance : distances)
			{
				for (uint32_t d = 0; d < kDirections; ++d)
				{
					const double camera[3]{ center[0] + directions[d][0] * distance,
						center[1] + directions[d][1] * distance, center[2] + directions[d][2] * distance };
					const double toCenter[3]{ center[0] - camera[0], center[1] - camera[1], center[2] - camera[2] };
					const double toCenterLength{ std::sqrt(
						toCenter[0] * toCenter[0] + toCenter[1] * toCenter[1] + toCenter[2] * toCenter[2]) };
					const bool culled{ toCenter[0] * axis[0] + toCenter[1] * axis[1] + toCenter[2] * axis[2]
						>= cutoff * toCenterLength + radius };
					if (!culled)
					{
						continue;
					}
					bool anyFrontFacing{ false };
					for (uint32_t t = 0; t < triangleCount && !anyFrontFacing; ++t)
					{
						const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
						const float* const p0{ drawnAt(mesh.meshletVertices[meshlet.vertexOffset + (packed & 0xFFu)]) };
						const float* const p1{ drawnAt(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 8) & 0xFFu)]) };
						const float* const p2{ drawnAt(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 16) & 0xFFu)]) };
						const double e1[3]{ static_cast<double>(p1[0]) - p0[0], static_cast<double>(p1[1]) - p0[1], static_cast<double>(p1[2]) - p0[2] };
						const double e2[3]{ static_cast<double>(p2[0]) - p0[0], static_cast<double>(p2[1]) - p0[1], static_cast<double>(p2[2]) - p0[2] };
						const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
						const double nLength{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
						if (nLength <= 0.0)
						{
							continue; // 量子化で面積 0 になった三角形は描かれない
						}
						// 表向き = 法線がカメラ側を向く(カメラ → 頂点 と法線が逆向き)。
						const double facing{ ((p0[0] - camera[0]) * n[0] + (p0[1] - camera[1]) * n[1] + (p0[2] - camera[2]) * n[2]) / nLength };
						anyFrontFacing = facing < -1e-9 * (distance + radius);
					}
					if (anyFrontFacing)
					{
						++audit.coneCulledFrontFacing;
					}
				}
			}
		}

		// LOD 球: グループ球 ⊇ member の LOD 球、共有先はビット一致。
		if (mesh.meshletCullInfo.size() == mesh.meshlets.size())
		{
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				for (const uint32_t member : group.members)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[member] };
					const double dx{ static_cast<double>(info.lodCenter[0]) - group.center[0] };
					const double dy{ static_cast<double>(info.lodCenter[1]) - group.center[1] };
					const double dz{ static_cast<double>(info.lodCenter[2]) - group.center[2] };
					const double reach{ std::sqrt(dx * dx + dy * dy + dz * dz) + info.lodRadius };
					if (reach > static_cast<double>(group.radius))
					{
						++audit.lodSpheresNotNested;
					}
					if (std::memcmp(info.parentCenter, group.center, sizeof(group.center)) != 0
						|| std::memcmp(&info.parentRadius, &group.radius, sizeof(float)) != 0)
					{
						++audit.lodSharedValueMismatch;
					}
				}
				for (const uint32_t generated : group.generated)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[generated] };
					if (std::memcmp(info.lodCenter, group.center, sizeof(group.center)) != 0
						|| std::memcmp(&info.lodRadius, &group.radius, sizeof(float)) != 0)
					{
						++audit.lodSharedValueMismatch;
					}
				}
			}
		}

		// インスタンス球(MeshletScene と同じ作り: AABB の中心 + 半対角 + 量子化ずれの上界)。
		const float quantMin[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
		const float quantMax[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
		audit.quantizationSlack = MeshVertexQuantizationSlack(quant, quantMin, quantMax);
		const Vector3f instanceCenter{ (mesh.boundsMin + mesh.boundsMax) * 0.5f };
		const Vector3f extent{ (mesh.boundsMax - mesh.boundsMin) * 0.5f };
		const float instanceRadius{ std::sqrt(extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY()
			+ extent.GetZ() * extent.GetZ()) + audit.quantizationSlack };
		for (size_t i = 0; i < mesh.vertices.size(); ++i)
		{
			const float* const p{ &drawn[i * 3] };
			const float* const original{ mesh.vertices[i].position };
			const double ox{ static_cast<double>(p[0]) - original[0] }, oy{ static_cast<double>(p[1]) - original[1] }, oz{ static_cast<double>(p[2]) - original[2] };
			audit.maxDrawnDeviation = (std::max)(audit.maxDrawnDeviation, std::sqrt(ox * ox + oy * oy + oz * oz));
			const double dx{ static_cast<double>(p[0]) - instanceCenter.GetX() };
			const double dy{ static_cast<double>(p[1]) - instanceCenter.GetY() };
			const double dz{ static_cast<double>(p[2]) - instanceCenter.GetZ() };
			if (std::sqrt(dx * dx + dy * dy + dz * dz) > static_cast<double>(instanceRadius))
			{
				++audit.verticesOutsideInstanceSphere;
			}
		}
		return audit;
	}
}
