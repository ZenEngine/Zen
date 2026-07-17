#include "MeshletScene.h"
#include <ZnRenderer/MeshFeature.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		// 列(基底ベクトル)の長さの最小/最大。最大値が球半径の保守的なワールド換算になる。
		void ColumnScaleRange(const float model[16], float& outMin, float& outMax)
		{
			float lengths[3]{};
			for (int c = 0; c < 3; ++c)
			{
				const float* column{ &model[c * 4] };
				lengths[c] = std::sqrt(column[0] * column[0] + column[1] * column[1] + column[2] * column[2]);
			}
			outMin = (std::min)((std::min)(lengths[0], lengths[1]), lengths[2]);
			outMax = (std::max)((std::max)(lengths[0], lengths[1]), lengths[2]);
		}
	}

	void MeshletScene::Update(const MeshFeature& meshes)
	{
		_records.clear();
		_prevRecords.clear();
		_slotRecords.clear();
		_resolveBuckets.clear();
		_visibleMeshletCapacity = 0;
		// resolve PSO → バケット index(小集合の線形 find-or-add で十分)。
		const auto bucketOf = [this](const rhi::PipelineHandle pipeline) -> uint32_t
		{
			for (size_t i = 0; i < _resolveBuckets.size(); ++i)
			{
				if (_resolveBuckets[i] == pipeline)
				{
					return static_cast<uint32_t>(i);
				}
			}
			_resolveBuckets.push_back(pipeline);
			return static_cast<uint32_t>(_resolveBuckets.size() - 1);
		};
		for (const MeshInstance& instance : meshes.Instances())
		{
			// MeshFeature の GBuffer 提出スキップと同一判定(共有必須)。false = レガシー描画のまま。
			if (!MeshletPathSupported(instance))
			{
				continue;
			}
			const StaticMeshRenderResource* mesh{ instance.mesh };

			MeshletInstanceGpu record{};
			static_assert(sizeof(record.model) == sizeof(Matrix44f));
			std::memcpy(record.model, &instance.transform, sizeof(record.model));

			// ローカル AABB → 内包球。
			const Vector3f center{ (mesh->BoundsMin() + mesh->BoundsMax()) * 0.5f };
			const Vector3f extent{ (mesh->BoundsMax() - mesh->BoundsMin()) * 0.5f };
			record.boundsCenterRadius[0] = center.GetX();
			record.boundsCenterRadius[1] = center.GetY();
			record.boundsCenterRadius[2] = center.GetZ();
			record.boundsCenterRadius[3] = std::sqrt(
				extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ());

			float minScale{ 0.0f };
			float maxScale{ 0.0f };
			ColumnScaleRange(record.model, minScale, maxScale);
			record.maxScale = maxScale;
			// bit0 = 非一様スケール: コーン軸が歪む=カリングが誤爆するので、シェーダ側でコーン判定を省略させる。
			record.flags = (maxScale > minScale * 1.01f) ? 0x1u : 0x0u;
			// bit1 = ミラー(負の行列式): 巻き順が画面上で反転する。コーン判定を省略し、ラスタは
			// インデックス順を入れ替えて CullMode::Back / SW の面積符号判定と整合させる。
			// (負スケール=巻き順反転の定石。固定機能ラスタはインスタンス毎に FrontCounterClockwise を
			// 切り替えられないため、GPU 駆動描画ではインデックス順の入れ替えで吸収する)
			{
				const float* c0{ &record.model[0] };
				const float* c1{ &record.model[4] };
				const float* c2{ &record.model[8] };
				const float det{
					c0[0] * (c1[1] * c2[2] - c1[2] * c2[1])
					- c0[1] * (c1[0] * c2[2] - c1[2] * c2[0])
					+ c0[2] * (c1[0] * c2[1] - c1[1] * c2[0]) };
				if (det < 0.0f)
				{
					record.flags |= 0x2u;
				}
			}

			// 前フレーム transform(並列配列)。初回 acquire(prevValid=false)は現 transform で代用
			// (= 静止扱い。occlusion は前フレーム空間で判定するため)。
			MeshletInstancePrevGpu prevRecord{};
			static_assert(sizeof(prevRecord.model) == sizeof(Matrix44f));
			const Matrix44f& prevTransform{ instance.prevValid ? instance.prevTransform : instance.transform };
			std::memcpy(prevRecord.model, &prevTransform, sizeof(prevRecord.model));
			float prevMinScale{ 0.0f };
			ColumnScaleRange(prevRecord.model, prevMinScale, prevRecord.maxScale);
			_prevRecords.push_back(prevRecord);

			record.vertexBufferSrv = _device.GetSrvIndex(mesh->VertexBuffer());
			record.meshletBufferSrv = _device.GetSrvIndex(mesh->MeshletBuffer());
			record.lodCount = static_cast<uint32_t>(mesh->MeshletLods().size());
			record.lodsOffsetBytes = mesh->MeshletLodsOffsetBytes();
			record.verticesOffsetBytes = mesh->MeshletVerticesOffsetBytes();
			record.trianglesOffsetBytes = mesh->MeshletTrianglesOffsetBytes();
			// クラスタ LOD DAG(v3)。cullInfoOffset!=0 なら CsMeshletCull が全クラスタを per-cluster cut する。
			record.cullInfoOffsetBytes = mesh->MeshletCullInfoOffsetBytes();
			record.totalMeshletCount = mesh->MeshletCount();
			// GPU ピッキング: メッシュレット経路は ID 再ラスタ(depth EQUAL)が LOD 簡約/変換式差で成立しない
			// ため、VisBuffer payload → instance → pickingId の直引きで解決する(抽出 CS が読む)。
			record.pickingId = instance.pickingId;

			// スロットテーブル: materialSlot → {パラメータブロック offset(bytes), リゾルブバケット}。
			// MeshletPathSupported 済み=全 submesh の slot が解決済みだが、meshlet の counts に埋まる slot が
			// 範囲外参照にならないよう submesh 数ぶん確保する(未結線の余剰 slot は slot0 と同じ内容で埋める)。
			record.slotTableOffset = static_cast<uint32_t>(_slotRecords.size());
			size_t slotCount{ instance.slotMaterials.size() };
			for (const SubMesh& subMesh : mesh->SubMeshes())
			{
				slotCount = (std::max)(slotCount, static_cast<size_t>(subMesh.materialSlot) + 1);
			}
			for (size_t slot = 0; slot < slotCount; ++slot)
			{
				const MeshMaterialBinding& binding{ slot < instance.slotMaterials.size()
					? instance.slotMaterials[slot]
					: instance.slotMaterials.front() };
				_slotRecords.push_back(SlotGpu{
					.paramOffset = binding.paramOffset,
					.bucketIndex = bucketOf(binding.resolvePipeline),
				});
			}
			_records.push_back(record);

			// 容量(スロット予約): DAG(v3)は全クラスタ [0,total) を予約(cut は per-cluster で空きスロットを残す)。
			// v2 は従来通り最大 LOD 段のメッシュレット数(1 段選択)。
			if (mesh->HasClusterDag())
			{
				_visibleMeshletCapacity += mesh->MeshletCount();
			}
			else
			{
				uint32_t maxLodMeshlets{ 0 };
				for (const MeshletLodRange& lod : mesh->MeshletLods())
				{
					maxLodMeshlets = (std::max)(maxLodMeshlets, lod.meshletCount);
				}
				_visibleMeshletCapacity += maxLodMeshlets;
			}
		}
		_instances.Upload(_records.data(), static_cast<uint32_t>(_records.size()));
		_prevTransforms.Upload(_prevRecords.data(), static_cast<uint32_t>(_prevRecords.size()));
		_slots.Upload(_slotRecords.data(), static_cast<uint32_t>(_slotRecords.size()));
	}
}
