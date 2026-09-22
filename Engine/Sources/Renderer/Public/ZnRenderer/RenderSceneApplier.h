#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderScene;

	/**
	* RenderSceneUpdate を RenderScene の feature 群へ適用する(描画側。RenderScene が所有)。
	* RenderObjectId → feature ハンドルの対応表を持ち、generation / sequence / sceneEpoch で
	* 遅着・再利用・破棄後の更新を弾く。**Engine(World / Component / ResourceManager)を include しない**
	* = 適用に必要なものは全部 packet の中にある、をコンパイルで保証する。
	*
	* 今は同期点で即時に呼ばれる(単一スレッド)。sim と描画を重ねる段では描画フレームの先頭で呼ぶ。
	*/
	class ZNRENDERER_API RenderSceneApplier final
	{
	public:
		explicit RenderSceneApplier(RenderScene& scene);
		~RenderSceneApplier();

		RenderSceneApplier(const RenderSceneApplier&) = delete;
		RenderSceneApplier& operator=(const RenderSceneApplier&) = delete;

		[[nodiscard]] RenderSceneUpdateResult Apply(const RenderSceneUpdate& update);

		/** 対応表の全描画物を feature から外す(scene の全消し。producer 側の ID 台帳とは独立)。 */
		void ReleaseAll();

		/** 追跡中の描画物数(テスト/診断用)。 */
		[[nodiscard]] size_t TrackedObjectCount() const noexcept { return _trackedCount; }
		[[nodiscard]] uint64_t LastAppliedSequence() const noexcept { return _lastSequence; }

	private:
		struct LightEntry final
		{
			uint32_t generation{ 0 }; // 0 = 空き
			RenderLightKind kind{ RenderLightKind::Directional };
			PointLightHandle point{};
			SpotLightHandle spot{};
			DirectionalLightHandle directional{};
		};

		void ReleaseLight(LightEntry& entry);

		RenderScene& _scene;
		std::vector<LightEntry> _lights{}; // RenderObjectId.index で引く(producer 側と同じ index 空間)
		size_t _trackedCount{ 0 };
		uint64_t _lastSequence{ 0 };
	};
}
