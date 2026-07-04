#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderView.h>
#include <cstring>
#include <utility>

namespace zen
{
	namespace
	{
		// シェーダ MeshForward.slang の MeshPushConstants(b0)と一致させること(80B = 20 dword)。
		struct MeshForwardPushConstants final
		{
			float model[16];
			uint32_t vertexBufferIndex;
			uint32_t vertexOffsetBytes;
			uint32_t materialBufferIndex; // bindless GpuMaterial バッファの SRV index
			uint32_t materialId;          // この submesh が引くマテリアル(= materialSlot)
		};
		static_assert(sizeof(MeshForwardPushConstants) == 80, "push 定数のサイズがシェーダと一致しない");
		static_assert(sizeof(Matrix44f) == 64, "Matrix44f は 16 float 連続(列優先)である前提");
	}

	MeshFeature::MeshFeature(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// この feature は描画技術(pipeline)のみ持つ。content(mesh/材質)は AcquireMesh で登録される(保持型)。
		// Deferred: G-Buffer(MRT 3 枚)へ baseColor / 法線 / roughness・metallic を書く(ライティングは後段)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("MeshGBuffer", "VsMeshGBuffer");
		desc.pixelShader = shaders.GetBytecode("MeshGBuffer", "PsMeshGBuffer");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::Back; // 背面カリング(前面=CW。裏返るなら frontCounterClockwise=true)。
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
		desc.numColorTargets = 3;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm; // baseColor
		desc.colorFormats[1] = rhi::TextureFormat::R16G16_Float;   // 法線(octahedral)
		desc.colorFormats[2] = rhi::TextureFormat::R8G8_Unorm;     // roughness, metallic
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshGBufferPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);
	}

	MeshFeature::~MeshFeature()
	{
		// geometry(asset 所有)も material(MaterialSystem 所有)も feature は持たない。pipeline のみ破棄。
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	MeshHandle MeshFeature::AcquireMesh(
		const StaticMeshRenderResource& mesh, std::vector<uint32_t> slotMaterialIds, const Matrix44f& transform)
	{
		return _instances.emplace(MeshInstance{ &mesh, std::move(slotMaterialIds), transform });
	}

	void MeshFeature::SetTransform(MeshHandle handle, const Matrix44f& transform)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->transform = transform;
		}
	}

	void MeshFeature::SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<uint32_t> slotMaterialIds)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->mesh = &mesh;
			instance->slotMaterialIds = std::move(slotMaterialIds);
		}
	}

	void MeshFeature::ReleaseMesh(MeshHandle handle)
	{
		_instances.erase(handle); // 無効/解放済みハンドルは version 不一致で no-op(冪等)
	}

	void MeshFeature::CollectDrawPackets(RenderView& view)
	{
		// per-view 定数(viewProj)は view 準備側(RenderViewport)が upload 済み。ここは収集のみ(GPU upload なし)。
		const rhi::GpuVA viewConstants{ view.ViewConstants() };
		// 共有マテリアルバッファの SRV は record 時に毎フレーム pull(再生成で index が変わっても常に最新)。
		const uint32_t materialBufferSrv{
			_materials != nullptr ? _materials->BufferSrvIndex() : rhi::InvalidBindlessIndex };

		for (const MeshInstance& instance : _instances)
		{
			const StaticMeshRenderResource& mesh{ *instance.mesh };
			MeshForwardPushConstants push{};
			std::memcpy(push.model, &instance.transform, sizeof(push.model));
			push.vertexBufferIndex = _device.GetSrvIndex(mesh.VertexBuffer());
			push.vertexOffsetBytes = 0;
			push.materialBufferIndex = materialBufferSrv; // 共有マテリアルバッファ(materialId で引く)

			const rhi::GpuVA indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"MeshGBuffer" }, _pipeline,
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, subMesh.materialSlot /*sortKey=materialSlot*/) };
				packet.state.viewConstants = viewConstants;
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;

				// slot→material 結線: materialSlot から共有バッファ内の materialId を引く(per-draw の push 定数)。
				push.materialId = (subMesh.materialSlot < instance.slotMaterialIds.size())
					? instance.slotMaterialIds[subMesh.materialSlot] : 0u;
				packet.SetPushConstants(push);

				view.AddDrawPacket(packet);
			}
		}
	}
}
