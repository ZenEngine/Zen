#pragma once
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/StaticMesh.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class ShaderLibrary;

	/**
	* メッシュ描画の FeatureProcessor(O3DE RPI 流)。シーン content(StaticMesh + 材質バッファ + transform)を
	* mesh インスタンスとして所有し、view ごとに DrawPacket を提出する。描画技術(pipeline)のみ自前で持つ。
	* content のロード/生成は合成ルートが行い `AddMeshInstance` で登録する(feature 自身は資産を読まない)。
	*/
	class MeshFeature final : public IRenderFeature
	{
	public:
		MeshFeature(rhi::Device& device, ShaderLibrary& shaders);
		~MeshFeature() override;

		/**
		* mesh インスタンスを登録する。GPU リソース(mesh / 材質バッファ)の所有はこの feature が引き取り、
		* デストラクタで破棄する(device より前)。materialBuffer は bindless GpuMaterial レコード配列。
		*/
		void AddMeshInstance(StaticMesh&& mesh, rhi::BufferHandle materialBuffer, const Matrix44f& transform);

		void CollectDrawPackets(RenderView& view) override;

	private:
		struct MeshInstance final
		{
			StaticMesh mesh{};
			rhi::BufferHandle materialBuffer{}; // materialSlot で ID 引きする GpuMaterial 配列
			Matrix44f transform{ Matrix44f::Identity };
		};

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		std::vector<MeshInstance> _instances{};
	};
}
