#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Misc/Paths.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// シェーダ MeshForward.slang の MeshPushConstants(b0)と一致させること(72B = 18 dword)。
		struct MeshForwardPushConstants final
		{
			float model[16];
			uint32_t vertexBufferIndex;
			uint32_t vertexOffsetBytes;
		};
		static_assert(sizeof(MeshForwardPushConstants) == 72, "push 定数のサイズがシェーダと一致しない");
		static_assert(sizeof(Matrix44f) == 64, "Matrix44f は 16 float 連続(列優先)である前提");

		// フォールバック cube(±0.5、面ごと法線、uv=0)。RenderMeshData(StaticMeshVertex=32B, uint32 index)。
		[[nodiscard]] RenderMeshData MakeCubeRenderMesh()
		{
			auto v = [](float px, float py, float pz, float nx, float ny, float nz) -> StaticMeshVertex
			{
				return StaticMeshVertex{ { px, py, pz }, { nx, ny, nz }, { 0.0f, 0.0f } };
			};
			RenderMeshData mesh{};
			mesh.vertices = {
				v(-0.5f,-0.5f, 0.5f, 0,0,1), v(0.5f,-0.5f, 0.5f, 0,0,1), v(0.5f,0.5f, 0.5f, 0,0,1), v(-0.5f,0.5f, 0.5f, 0,0,1),     // +Z
				v(0.5f,-0.5f,-0.5f, 0,0,-1), v(-0.5f,-0.5f,-0.5f, 0,0,-1), v(-0.5f,0.5f,-0.5f, 0,0,-1), v(0.5f,0.5f,-0.5f, 0,0,-1), // -Z
				v(-0.5f,-0.5f,-0.5f, -1,0,0), v(-0.5f,-0.5f,0.5f, -1,0,0), v(-0.5f,0.5f,0.5f, -1,0,0), v(-0.5f,0.5f,-0.5f, -1,0,0), // -X
				v(0.5f,-0.5f,0.5f, 1,0,0), v(0.5f,-0.5f,-0.5f, 1,0,0), v(0.5f,0.5f,-0.5f, 1,0,0), v(0.5f,0.5f,0.5f, 1,0,0),         // +X
				v(-0.5f,0.5f,0.5f, 0,1,0), v(0.5f,0.5f,0.5f, 0,1,0), v(0.5f,0.5f,-0.5f, 0,1,0), v(-0.5f,0.5f,-0.5f, 0,1,0),         // +Y
				v(-0.5f,-0.5f,-0.5f, 0,-1,0), v(0.5f,-0.5f,-0.5f, 0,-1,0), v(0.5f,-0.5f,0.5f, 0,-1,0), v(-0.5f,-0.5f,0.5f, 0,-1,0), // -Y
			};
			for (uint32_t face = 0; face < 6; ++face)
			{
				const uint32_t b{ face * 4 };
				mesh.indices.insert(mesh.indices.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 });
			return mesh;
		}

		[[nodiscard]] StaticMesh CreateStaticMesh(rhi::Device& device, const RenderMeshData& data, const char8_t* debugName)
		{
			std::vector<SubMesh> subMeshes;
			subMeshes.reserve(data.subMeshes.size());
			for (const StaticMeshSubMesh& sm : data.subMeshes)
			{
				subMeshes.push_back(SubMesh{ sm.indexCount, sm.firstIndex, 0, sm.materialSlot });
			}
			const Span<const std::byte> vertexBytes{
				reinterpret_cast<const std::byte*>(data.vertices.data()), data.vertices.size() * sizeof(StaticMeshVertex) };
			const Span<const std::byte> indexBytes{
				reinterpret_cast<const std::byte*>(data.indices.data()), data.indices.size() * sizeof(uint32_t) };
			return StaticMesh::Create(device, vertexBytes, static_cast<uint32_t>(sizeof(StaticMeshVertex)),
				indexBytes, rhi::IndexFormat::Uint32, Span<const SubMesh>{ subMeshes.data(), subMeshes.size() }, debugName);
		}
	}

	MeshFeature::MeshFeature(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// dev: Saved/Mesh.znasset があればそれを描く。無ければフォールバック cube。
		const Path meshPath{ PathOps::Combine(Paths::EngineDirectory(), u8"Saved/Mesh.znasset") };
		RenderMeshData data{};
		if (!ReadMeshAssetFile(meshPath.c_str(), data) || data.vertices.empty())
		{
			data = MakeCubeRenderMesh();
		}
		_mesh = CreateStaticMesh(device, data, u8"StaticMesh");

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
		_mesh.Destroy(_device);
	}

	RGTextureHandle MeshFeature::AddPasses(
		RenderGraph& graph, const RenderView& view, RGTextureHandle color, RGTextureHandle depth)
	{
		_viewProj = view.viewProj;

		struct MeshPassData final
		{
			RGTextureHandle color;
			RGTextureHandle depth;
		};

		const MeshPassData& passData{ graph.AddRasterPass<MeshPassData>(
			u8"MeshForward",
			[&](RenderGraphBuilder& builder, MeshPassData& data)
			{
				data.color = builder.UseColorTarget(color, rhi::RenderTargetAction::Load_Store);
				data.depth = builder.UseDepthTarget(depth, rhi::DepthStencilTargetAction::Load_Store, 0.0f);
			},
			[this](const RenderGraphRegistry& /*registry*/, const MeshPassData& /*data*/, rhi::CommandContext& commandContext)
			{
				const rhi::TransientAllocation viewAllocation{ _device.AllocateTransient(sizeof(Matrix44f), 256) };
				std::memcpy(viewAllocation.cpuAddress, &_viewProj, sizeof(Matrix44f));

				commandContext.SetPipeline(_pipeline);
				commandContext.SetFrameConstants(viewAllocation.gpuAddress);
				commandContext.SetIndexBuffer(
					_device.GetGpuAddress(_mesh.IndexBuffer()), _mesh.IndexSizeInBytes(), _mesh.GetIndexFormat());

				MeshForwardPushConstants push{};
				std::memcpy(push.model, &Matrix44f::Identity, sizeof(push.model));
				push.vertexBufferIndex = _device.GetSrvIndex(_mesh.VertexBuffer());
				push.vertexOffsetBytes = 0;
				commandContext.SetPushConstants(push);

				for (const SubMesh& subMesh : _mesh.SubMeshes())
				{
					commandContext.DrawIndexed(subMesh.indexCount, 1, subMesh.firstIndex, subMesh.baseVertex, 0);
				}
			}) };

		return passData.color;
	}
}
