#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class ShaderLibrary;
	class PsoCache;
	class ViewportHistory;

	/**
	* Volumetric Fog(froxel 型)のリソース保持(Docs/Design/VolumetricFog.md)。PSO と、ビュー(ViewportHistory)ごとの
	* 永続「積分済みボリューム」(水パス等が bindless の安定 SRV で読むため永続。履歴は ViewportHistory::fogHistory)。
	* グラフのパス構築は RenderPipeline::AddVolumetricFogPasses が行う(シャドウ/クラスタの Read 宣言と
	* LightingPassConstants の充填を遅延/水パスと同じ helper で共有するため)。
	*/
	class VolumetricFogPass final
	{
	public:
		static constexpr float kFogNearMeters{ 0.5f }; // VolumetricFog.slang kFogNearMeters と一致
		static constexpr uint32_t kSlices{ 64 };
		static constexpr uint32_t kCellPixels{ 8 };   // froxel 1 セル = 8×8 ピクセル
		static constexpr uint32_t kMaxViews{ 8 };

		VolumetricFogPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VolumetricFogPass();
		VolumetricFogPass(const VolumetricFogPass&) = delete;
		VolumetricFogPass& operator=(const VolumetricFogPass&) = delete;

		/** ビューの永続リソース(積分済みボリューム)を確保/リサイズし、その安定 SRV を返す(フレーム頭に呼ぶ)。 */
		[[nodiscard]] uint32_t PrepareView(const ViewportHistory& state, uint32_t width, uint32_t height);
		[[nodiscard]] rhi::TextureHandle IntegratedTexture(const ViewportHistory& state) const noexcept;
		/** 積分済みボリュームが一度でも書かれたか(import の現在状態の決定用)。 */
		[[nodiscard]] bool IntegratedWritten(const ViewportHistory& state) const noexcept;
		void MarkIntegratedWritten(const ViewportHistory& state) noexcept;

		[[nodiscard]] rhi::PipelineHandle InjectPipeline() const noexcept { return _inject; }
		[[nodiscard]] rhi::PipelineHandle ScatterPipeline() const noexcept { return _scatter; }
		[[nodiscard]] rhi::PipelineHandle IntegratePipeline() const noexcept { return _integrate; }
		[[nodiscard]] rhi::PipelineHandle CompositePipeline() const noexcept { return _composite; }

		[[nodiscard]] static uint32_t GridX(const uint32_t width) noexcept { return (width + kCellPixels - 1) / kCellPixels; }
		[[nodiscard]] static uint32_t GridY(const uint32_t height) noexcept { return (height + kCellPixels - 1) / kCellPixels; }

	private:
		struct ViewResources final
		{
			const ViewportHistory* key{ nullptr };
			rhi::TextureHandle integrated{};
			uint32_t srv{ 0xFFFFFFFFu };
			uint32_t gridX{ 0 };
			uint32_t gridY{ 0 };
			bool written{ false };
		};
		[[nodiscard]] ViewResources* Find(const ViewportHistory& state) noexcept;
		[[nodiscard]] const ViewResources* Find(const ViewportHistory& state) const noexcept;

		rhi::Device& _device;
		rhi::PipelineHandle _inject{};
		rhi::PipelineHandle _scatter{};
		rhi::PipelineHandle _integrate{};
		rhi::PipelineHandle _composite{};
		ViewResources _views[kMaxViews]{};
		uint32_t _viewCount{ 0 };
	};
}
