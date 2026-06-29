#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;
	struct GpuLight;

	/**
	* Deferred のライティングパスが使う永続リソースの保有者。
	* - フルスクリーンのライティング PSO(DeferredLighting.slang)
	* - ライトバッファ(bindless ByteAddressBuffer)。中身は毎フレーム SetLights で更新する。
	*
	* G-Buffer の生成は MeshFeature(geometry)が、パスの編成は RenderViewport が担う。
	* この型は「ライティングに必要な PSO とライト配列」だけを所有する(MeshFeature と対称)。
	* ライトの収集(EntityWorld の LightComponent 走査)は合成ルート(EngineLoop)が行い SetLights で渡す。
	*/
	class DeferredRenderer final
	{
	public:
		DeferredRenderer(rhi::Device& device, ShaderLibrary& shaders);
		~DeferredRenderer();

		DeferredRenderer(const DeferredRenderer&) = delete;
		DeferredRenderer& operator=(const DeferredRenderer&) = delete;

		/** ライト配列を GPU バッファへ更新する(毎フレーム)。容量不足なら拡張(再生成)する。 */
		void SetLights(const GpuLight* lights, uint32_t count);

		[[nodiscard]] rhi::PipelineHandle LightingPipeline() const { return _pipeline; }
		[[nodiscard]] uint32_t LightBufferSrv() const { return _lightBufferSrv; }
		[[nodiscard]] uint32_t LightCount() const { return _lightCount; }

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::BufferHandle _lightBuffer{};
		uint32_t _lightBufferSrv{ rhi::InvalidBindlessIndex };
		uint32_t _lightCount{ 0 };
		uint32_t _lightCapacity{ 0 };
	};
}
