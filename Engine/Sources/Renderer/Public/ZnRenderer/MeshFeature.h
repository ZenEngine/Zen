#pragma once
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/StaticMesh.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;

	/** Phase1: 単一の cube を前方シェーディングで描く IRenderFeature(視点は RenderFeatureView.viewProj)。 */
	class MeshFeature final : public IRenderFeature
	{
	public:
		MeshFeature(rhi::Device& device, ShaderLibrary& shaders);
		~MeshFeature() override;

		[[nodiscard]] RGTextureHandle AddPasses(
			RenderGraph& graph, const RenderFeatureView& view, RGTextureHandle color, RGTextureHandle depth) override;

	private:
		rhi::Device& _device;
		StaticMesh _mesh{};
		rhi::PipelineHandle _pipeline{};
		Matrix44f _viewProj{ Matrix44f::Identity };
	};
}
