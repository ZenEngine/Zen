#include <ZnRenderer/MeshFeature.h>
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
		// この feature は描画技術(pipeline)のみ持つ。content(mesh/材質)は AddMeshInstance で登録される。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("MeshForward", "VsMeshForward");
		desc.pixelShader = shaders.GetBytecode("MeshForward", "PsMeshForward");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::Back; // 背面カリング(前面=CW。裏返るなら frontCounterClockwise=true)。
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshForwardPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);
	}

	MeshFeature::~MeshFeature()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
		for (MeshInstance& instance : _instances)
		{
			if (instance.materialBuffer.IsValid()) { _device.DestroyBuffer(instance.materialBuffer); }
			instance.mesh.Destroy(_device);
		}
	}

	void MeshFeature::AddMeshInstance(StaticMesh&& mesh, rhi::BufferHandle materialBuffer, const Matrix44f& transform)
	{
		_instances.push_back(MeshInstance{ std::move(mesh), materialBuffer, transform });
	}

	void MeshFeature::CollectDrawPackets(RenderView& view)
	{
		// per-view 定数(viewProj)は view 準備側(RenderViewport)が upload 済み。ここは収集のみ(GPU upload なし)。
		const rhi::GpuVA frameConstants{ view.ViewConstants() };

		for (const MeshInstance& instance : _instances)
		{
			MeshForwardPushConstants push{};
			std::memcpy(push.model, &instance.transform, sizeof(push.model));
			push.vertexBufferIndex = _device.GetSrvIndex(instance.mesh.VertexBuffer());
			push.vertexOffsetBytes = 0;
			push.materialBufferIndex = _device.GetSrvIndex(instance.materialBuffer);

			const rhi::GpuVA indexBufferVA{ _device.GetGpuAddress(instance.mesh.IndexBuffer()) };
			for (const SubMesh& subMesh : instance.mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					StringId{ u8"MeshForward" }, _pipeline,
					indexBufferVA, instance.mesh.IndexSizeInBytes(), instance.mesh.GetIndexFormat(),
					subMesh.indexCount, subMesh.materialSlot /*sortKey=materialSlot*/) };
				packet.state.frameConstants = frameConstants;
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;

				// materialSlot を materialId としてレコードを bindless 引きする(per-draw の push 定数)。
				push.materialId = subMesh.materialSlot;
				packet.SetPushConstants(push);

				view.AddDrawPacket(packet);
			}
		}
	}
}
