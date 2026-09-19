#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry / ViewportId
#include <ZnCore/Misc/Guid.h>

#include <cstdint>
#include <deque>
#include <memory>

namespace zen
{
	class EditorLinkSubsystem;
	class AnimationPreviewController;
	class IViewportClient;
	class MaterialPreviewControllerHolder;
	class PreviewScene;
	class RenderSystem;
	class ResourceManager;

	/**
	* アセットサムネイルの**窓なし**描画サブシステム(RenderAssetThumbnailMsg → 描画 → readback →
	* AssetThumbnailReadyMsg)。UE のサムネイルレンダラ相当。
	*
	* 仕組み: PreviewScene(型ごとに独立ステージ)+ ウィンドウを持たない ViewportContext を組み、
	* UiRenderer::RequestViewportCapture でオーバーレイ窓のグラフに相乗り描画+readback する
	* (窓合成には乗らない=画面に出ない)。ロード完了(FocusOn 済み)を待ってから 1 フレームだけ描く。
	* 要求は直列処理(サムネイルは補助機能。フレームレートへの影響を 1 job/フレームで抑える)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API AssetThumbnailSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		AssetThumbnailSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
			ResourceManager& resources, ViewportContextRegistry& viewports, TickScheduler& tickScheduler);
		~AssetThumbnailSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/**
		* 描画要求(IPC/コンソールから。適用は次の FrameBegin)。
		* skeleton/skinnedMesh は AnimClip 専用(エディタ解決済み。cooked クリップは骨格参照を持たない)。
		*/
		void Request(const Guid& assetGuid, AssetTypeId assetType, uint32_t size,
			const Guid& skeletonGuid = Guid{}, const Guid& skinnedMeshGuid = Guid{});

	private:
		struct PendingRequest final
		{
			Guid guid{};
			AssetTypeId assetType{};
			uint32_t size{ 256 };
			Guid skeletonGuid{};    // AnimClip 専用
			Guid skinnedMeshGuid{}; // AnimClip 専用(無効 = ボーンのみ)
		};

		enum class Phase : uint8_t
		{
			Idle,        // キュー待ち
			Loading,     // アセットロード待ち(コントローラの FocusOn 前)
			Warmup,      // ロード後の猶予(prefab の参照メッシュ解決等)
			CaptureWait, // capture armed → readback 完了待ち
		};

		void ProcessQueue();                    // FrameBegin: 次の要求を開始
		void Update(float deltaSeconds);        // PreRender: ロード監視 → capture → 送信
		void EndFrame();                        // PostRender: 各ステージの retire 前進
		void EnsureStage();
		void UpdateEnvironment();               // 既定環境(HDR キューブ)のロード完了を各シーンへ反映
		void AbortCurrent(const char8_t* reason);
		[[nodiscard]] bool IsCurrentAssetReady() const;

		RenderSystem& _renderSystem;
		ResourceManager& _resources;
		ViewportContextRegistry& _viewports;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };

		std::deque<PendingRequest> _queue{};
		PendingRequest _current{};
		Phase _phase{ Phase::Idle };
		uint32_t _framesInPhase{ 0 };
		uint64_t _requestCounter{ 0 };

		struct Stage; // PreviewScene×4(mesh/prefab/material/anim)+コントローラ+viewport+client の実体
		std::unique_ptr<Stage> _stage;

		TickFunction _processTick{};
		TickFunction _updateTick{};
		TickFunction _endFrameTick{};
	};
}
