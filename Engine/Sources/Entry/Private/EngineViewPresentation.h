#pragma once
#include <ZnEngine/ViewPresentation.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/ViewportId.h>
#include <cstdint>

namespace zen
{
	class RenderSystem;

	/**
	* IViewPresentation の実装(メイン viewport の画面フェード + 見え方の先読み)。VideoMemoryBudget.md §8.2 段階 5。
	* 先読みは RenderSystem::PrefetchView(ゲートは上限フレームで必ず終端 = 待ち続けない)。暗転明けは ScreenFade が
	* テクスチャの待ちを求めたら今のカメラの見え方を先読みし、そのゲートの終端で戻し始める。
	*/
	class EngineViewPresentation final : public IViewPresentation
	{
	public:
		EngineViewPresentation(RenderSystem& renderSystem, ViewportContextRegistry& viewports, ViewportId mainViewport);

		ScreenFade* GetScreenFade(int32_t view) override;
		uint32_t PrefetchCamera(int32_t view, const CameraState& camera, float maxWaitSeconds) override;
		ViewPrefetchStatus GetPrefetchStatus(uint32_t ticket) const override;
		void CancelPrefetch(uint32_t ticket) override;

		/** 1 フレーム進める(ExtractFrame が view の入力を写す直前)。フェード量はメイン viewport の設定へ写す。 */
		void Update(float deltaSeconds);

		void SetFadeMaxWaitSeconds(const float seconds) noexcept { _fadeMaxWaitSeconds = seconds; }

	private:
		RenderSystem& _renderSystem;
		ViewportContextRegistry& _viewports;
		ViewportId _mainViewport{};
		ScreenFade _fade{};
		uint32_t _fadeTicket{ 0 };
		float _fadeMaxWaitSeconds{ 3.0f };
	};
}
