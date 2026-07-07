#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderView.h>
// シェーダ MeshMaterial.slang の push 定数(b0)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/MeshGBuffer.VsMeshGBufferMaterial.g.h>
// TAA velocity パスの push 定数(独自 136B。専用収集なので G-Buffer レイアウトと独立)。
#include <Passes/MeshVelocity.VsMeshVelocity.g.h>
// GPU ピッキング / 選択アウトラインの push 定数(いずれも専用収集の 80B)。
#include <Passes/MeshPicking.VsMeshPicking.g.h>
#include <Passes/SelectionOutline.VsSelectionMask.g.h>
#include <cstring>
#include <utility>

namespace zen
{
	namespace
	{
		// MeshMaterial.slang の MeshPushConstants(80B = 20 dword)。手書きミラー禁止。
		using MeshPushConstants = generated::targets::windows_dx12::MeshPushConstantsCB;
		static_assert(sizeof(MeshPushConstants) == 80, "push 定数のサイズがシェーダと一致しない");
		static_assert(sizeof(Matrix44f) == 64, "Matrix44f は 16 float 連続(列優先)である前提");
	}

	MeshFeature::MeshFeature(rhi::Device& device)
		: _device{ device }
	{
		// この feature は content(mesh/材質)への結線のみ保持する。PSO はマテリアル由来
		// (MeshMaterialBinding。所有は MaterialShaderCache)、geometry は資産(ResourceManager)所有。
	}

	MeshFeature::~MeshFeature() = default;

	MeshHandle MeshFeature::AcquireMesh(
		const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials, const Matrix44f& transform)
	{
		// prev は現在値で初期化(初フレームに velocity を出さない)。
		return _instances.emplace(MeshInstance{ &mesh, std::move(slotMaterials), transform, transform, true });
	}

	void MeshFeature::SetTransform(MeshHandle handle, const Matrix44f& transform)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->transform = transform;
		}
	}

	void MeshFeature::SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->mesh = &mesh;
			instance->slotMaterials = std::move(slotMaterials);
		}
	}

	void MeshFeature::ReleaseMesh(MeshHandle handle)
	{
		if (const MeshInstance* instance{ _instances.get(handle) }; instance != nullptr && instance->selected)
		{
			--_selectedCount; // 選択中のまま消えるインスタンスのぶんカウントを戻す
		}
		_instances.erase(handle); // 無効/解放済みハンドルは version 不一致で no-op(冪等)
	}

	void MeshFeature::SetPickingId(MeshHandle handle, uint32_t pickingId)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->pickingId = pickingId;
		}
	}

	void MeshFeature::SetSelected(MeshHandle handle, bool selected)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			if (instance->selected != selected)
			{
				instance->selected = selected;
				_selectedCount += selected ? 1u : static_cast<uint32_t>(-1);
			}
		}
	}

	void MeshFeature::ClearSelection()
	{
		if (_selectedCount == 0)
		{
			return;
		}
		for (MeshInstance& instance : _instances)
		{
			instance.selected = false;
		}
		_selectedCount = 0;
	}

	void MeshFeature::CollectDrawPackets(RenderView& view)
	{
		// per-view 定数(viewProj)は view 準備側(RenderViewport)が upload 済み。ここは収集のみ(GPU upload なし)。
		const rhi::GpuVirtualAddress viewConstants{ view.ViewConstants() };
		// 共有マテリアルバッファの SRV は record 時に毎フレーム pull(再生成で index が変わっても常に最新)。
		const uint32_t materialBufferSrv{
			_materials != nullptr ? _materials->BufferSrvIndex() : rhi::InvalidBindlessIndex };

		for (const MeshInstance& instance : _instances)
		{
			const StaticMeshRenderResource& mesh{ *instance.mesh };
			MeshPushConstants push{};
			std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
			push.gVertexBufferIndex = _device.GetSrvIndex(mesh.VertexBuffer());
			push.gVertexOffsetBytes = 0;
			push.gMaterialBufferIndex = materialBufferSrv; // 共有パラメータバッファ(offset で Load)

			const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				// slot→material 結線: PSO(マテリアルシェーダ)とパラメータオフセットを slot から引く。
				const MeshMaterialBinding binding{ (subMesh.materialSlot < instance.slotMaterials.size())
					? instance.slotMaterials[subMesh.materialSlot] : MeshMaterialBinding{} };
				if (!binding.pipeline.IsValid())
				{
					continue; // 結線未解決(既定すら無い初期化順)は描かない
				}

				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"MeshGBuffer" }, binding.pipeline,
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, subMesh.materialSlot /*sortKey=materialSlot*/) };
				packet.state.viewConstants = viewConstants;
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;

				push.gMaterialParamOffset = binding.paramOffset;
				packet.SetPushConstants(push);

				view.AddDrawPacket(packet);
			}
		}
	}

	void MeshFeature::CollectVelocityPackets(RenderView& view) const
	{
		// 動いたインスタンスだけ(静的シーンでは 0 draw)。PSO/b1 はパス先頭で set-once するため
		// packet 側は無効/0 で積む(シャドウ深度パス=ShadowDrawSupport と同じ「pass 側で差し替える」規約)。
		using VelocityPushConstants = generated::targets::windows_dx12::VelocityPushConstantsCB;
		for (const MeshInstance& instance : _instances)
		{
			if (!instance.prevValid
				|| std::memcmp(&instance.transform, &instance.prevTransform, sizeof(Matrix44f)) == 0)
			{
				continue;
			}
			const StaticMeshRenderResource& mesh{ *instance.mesh };
			VelocityPushConstants push{};
			std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
			std::memcpy(&push.gPrevModel, &instance.prevTransform, sizeof(push.gPrevModel));
			push.gVertexBufferIndex = _device.GetSrvIndex(mesh.VertexBuffer());
			push.gVertexOffsetBytes = 0;

			const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"MeshVelocity" }, rhi::PipelineHandle{},
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, 0 /*sortKey*/) };
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;
				packet.SetPushConstants(push);
				view.AddDrawPacket(packet);
			}
		}
	}

	void MeshFeature::CollectPickingPackets(RenderView& view) const
	{
		// 全インスタンスを pickingId 付きで提出(0 = ピック対象外はスキップ)。PSO/b1 はパス側 set-once。
		using PickingPushConstants = generated::targets::windows_dx12::PickingPushConstantsCB;
		for (const MeshInstance& instance : _instances)
		{
			if (instance.pickingId == 0)
			{
				continue;
			}
			const StaticMeshRenderResource& mesh{ *instance.mesh };
			PickingPushConstants push{};
			std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
			push.gVertexBufferIndex = _device.GetSrvIndex(mesh.VertexBuffer());
			push.gVertexOffsetBytes = 0;
			push.gPickingId = instance.pickingId;

			const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"MeshPicking" }, rhi::PipelineHandle{},
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, 0 /*sortKey*/) };
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;
				packet.SetPushConstants(push);
				view.AddDrawPacket(packet);
			}
		}
	}

	void MeshFeature::CollectSelectionMaskPackets(RenderView& view) const
	{
		// selected なインスタンスだけ(選択なしは 0 draw)。PSO/b1 はパス側 set-once。
		using MaskPushConstants = generated::targets::windows_dx12::MaskPushConstantsCB;
		for (const MeshInstance& instance : _instances)
		{
			if (!instance.selected)
			{
				continue;
			}
			const StaticMeshRenderResource& mesh{ *instance.mesh };
			MaskPushConstants push{};
			std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
			push.gVertexBufferIndex = _device.GetSrvIndex(mesh.VertexBuffer());
			push.gVertexOffsetBytes = 0;

			const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"SelectionMask" }, rhi::PipelineHandle{},
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, 0 /*sortKey*/) };
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;
				packet.SetPushConstants(push);
				view.AddDrawPacket(packet);
			}
		}
	}

	void MeshFeature::EndFrame()
	{
		for (MeshInstance& instance : _instances)
		{
			instance.prevTransform = instance.transform;
			instance.prevValid = true;
		}
	}
}
