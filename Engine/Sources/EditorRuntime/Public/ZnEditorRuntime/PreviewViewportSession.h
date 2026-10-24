#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry / ViewportId
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnAppCore/PlatformBase/InputTypes.h> // Key(UI レイアウトプレビューの表示操作キー)
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <memory>
#include <vector>

struct ImGuiContext; // 前方宣言はグローバル名前空間で(zen:: 内だと別型になる)

namespace zen
{
	class RenderSystem;
	class ResourceManager;
	struct AnimPreviewDocumentInfo;
	struct AnimPreviewTimeInfo;
	struct EffectPreviewStatsInfo;
	struct EffectPreviewState;
	struct EffectPreviewSnapshotInfo;
	struct UiLayoutPreviewEvent;

	/**
	* プレビュー 1 セッションの実体 = {第 2 OS ウィンドウ + PreviewScene + orbit viewport client +
	* ViewportContext + 環境マップ + アセット別コントローラ} の束(UE の各アセットエディタが
	* FPreviewScene+client+viewport を所有するのと同じ切り分け)。
	*
	* 描画は UiRenderer の per-window 経路に「全面 1 item を発行する普通の窓」として乗る。
	* 入力は共有 InputRouter を迂回して orbit client へ直結(全面 1 viewport=hit-test 不要)。
	* view mode / 露出は ViewportContext::Settings()(所有者)へ書く — pipeline へは触らない。
	* 駆動(ProcessRequests 相当の要求適用/UpdateAndDraw/DetachInput)は
	* PreviewSessionSubsystem が TickScheduler 経由で行う。
	*/
	class ZNEDITORRUNTIME_API PreviewViewportSession final
	{
	public:
		PreviewViewportSession(RenderSystem& renderSystem, ResourceManager& resources,
			ViewportContextRegistry& viewports);
		~PreviewViewportSession();

		PreviewViewportSession(const PreviewViewportSession&) = delete;
		PreviewViewportSession& operator=(const PreviewViewportSession&) = delete;

		/** 窓を開く(未生成なら生成、生成済みなら再表示。CreateViewport は冪等)。 */
		void EnsureWindowOpen();

		/** 窓を隠す(非可視=描画ループから外れる。窓/スワップチェーンは保持)。 */
		void Hide();

		/** ×ボタン(WM_CLOSE)要求を消費する(true = 呼び出し側が Hide 等のクローズ手順を行う)。 */
		[[nodiscard]] bool ConsumeWindowCloseRequest();

		/** この窓の ViewportContext(未生成は invalid。viewport キャプチャの対象解決)。 */
		[[nodiscard]] ViewportId Viewport() const noexcept;

		/** 埋め込み対象のネイティブウィンドウハンドル(未生成は 0)。 */
		[[nodiscard]] uint64_t WindowHandle() const;

		/** StaticMesh を表示する(非同期ロード → Ready フレームで FocusOn。requestId は単調増加)。 */
		void ShowStaticMesh(const Guid& meshGuid, uint64_t requestId);

		/** SkinnedMesh を表示する(バインドポーズ。経路は StaticMesh と同じコントローラ)。 */
		void ShowSkinnedMesh(const Guid& meshGuid, uint64_t requestId);

		/**
		* Prefab をインスタンス化して表示する(cooked はネスト焼き込み済み=複数メッシュ)。
		* 非同期ロード → Ready フレームで spawn → 参照メッシュ解決後に合成 bounds へ FocusOn。
		*/
		void ShowPrefab(const Guid& prefabGuid, uint64_t requestId);

		/**
		* Material をプレビュー球(手続き生成 UV 球)+ OverrideMaterials[0] で表示する
		* (サムネイル生成と同じ MaterialPreviewController。マテリアルエディタの埋め込みビューポート用)。
		*/
		void ShowMaterial(const Guid& materialGuid, uint64_t requestId);

		/**
		* Effect(Zen.Effect)を原点に置いて流す(足元に床。EffectPreviewController)。
		* Effect エディタの埋め込みビューポート用。指標は ConsumeEffectStats で取り出す。
		*/
		void ShowEffect(const Guid& effectGuid, uint64_t requestId);

		/** Effect プレビューの状態(宣言的全量。SetEffectPreviewStateMsg の適用先)。 */
		void SetEffectPreviewState(const EffectPreviewState& state);

		/** Effect プレビューの指標(約 4 回 / 秒で 1 回だけ true。ZPRB 化と送信は subsystem の責務)。 */
		[[nodiscard]] bool ConsumeEffectStats(EffectPreviewStatsInfo& outInfo);

		/** Effect プレビューの粒のスナップショット(要求 1 回につき 1 回だけ true。送信は subsystem の責務)。 */
		[[nodiscard]] bool ConsumeEffectSnapshot(EffectPreviewSnapshotInfo& outInfo);

		/**
		* UI レイアウト(Zen.UiLayout)のライブプレビュー。窓に UiSystem の面を付け、SetUiLayoutPreviewState で
		* 届くマークアップをランタイムそのもので表示する。クリックはノード選択(カメラは固定)。
		*/
		void ShowUiLayout();
		/** マークアップ・選択・決めた解像度(宣言的全量。SetUiLayoutPreviewStateMsg の適用先。解像度 0 = 既定)。 */
		void SetUiLayoutPreviewState(StringView markup, StringView selectedPath, int32_t designWidth, int32_t designHeight);
		/** 出来事(ノード選択・表示結果)を 1 件取り出す。ZPRB 化と送信は subsystem の責務。 */
		[[nodiscard]] bool ConsumeUiLayoutEvent(UiLayoutPreviewEvent& outEvent);

		/** この窓のスクリーンショット(次の描画で PNG 保存。スタンドアロン検証用)。 */
		void RequestScreenshot(StringView fileName);

		/** Skeleton('SKEL')を bind pose のボーン表示で開く。 */
		void ShowSkeleton(const Guid& skeletonGuid, uint64_t requestId);

		/**
		* AnimClip('ANIM')をボーン再生で開く(skeleton はエディタ解決済みの組で届く)。
		* skinnedMeshGuid 有効時は同 FBX 由来の SkinnedMesh を重ねて表示し、anim コントローラの
		* ポーズで駆動する(無効 = ボーンのみ)。
		*/
		void ShowAnimClip(const Guid& skeletonGuid, const Guid& clipGuid, const Guid& skinnedMeshGuid,
			uint64_t requestId);

		/** アニメプレビューの再生状態(宣言的全量。SetAnimPreviewStateMsg の適用先)。 */
		void SetAnimPlaybackState(bool playing, bool loop, float rate, float time, uint32_t seekSeq,
			uint64_t selectedJointPathHash);

		/** ロード完了 document(1 回だけ true。ZPRB 化と送信は subsystem の責務)。 */
		[[nodiscard]] bool ConsumeAnimDocument(AnimPreviewDocumentInfo& outInfo);

		/** 権威時刻の変化+選択 joint の評価ポーズ(1 回だけ true)。 */
		[[nodiscard]] bool ConsumeAnimTimeChanged(AnimPreviewTimeInfo& outInfo);

		/** ビューポートクリックのボーン選択結果(1 回だけ true。0 = 空クリック=解除)。 */
		[[nodiscard]] bool ConsumeAnimJointPicked(uint64_t& outPathHash);

		/** この viewport の表示モード(ViewportContext::Settings() へ書く)。 */
		void SetViewMode(ViewMode mode);

		/** HDR 環境マップの ON/OFF(OFF = 手続きスカイ)。マップ未ロード時は no-op。 */
		void SetEnvironmentEnabled(bool enabled);

		/**
		* HDR 環境の表示設定(UE の Preview Scene Settings 相当。エディタのユーザー設定が真実で、
		* 窓ごとに送られる): 向き(度)・強度・背景表示(OFF = IBL のみ+チェッカー背景)・背景ぼかし(mip)。
		*/
		void SetEnvironmentRotation(float degrees);
		void SetEnvironmentIntensity(float intensity);
		void SetEnvironmentBackgroundVisible(bool visible);
		void SetEnvironmentBackgroundBlur(float mip);

		/** 内包コリジョン(凸包/トライメッシュ)のワイヤ表示(preview.collision)。 */
		void SetCollisionVisible(bool visible);

		/** スキンメッシュの離散 LOD 強制(preview.lod): -1 = 自動(画面被覆率) 0.. = 固定。 */
		void SetSkinnedLod(int32_t lod);

		/**
		* コリジョン表示オーバーライド(エディタの Generate/Clear 直後=未保存データの即時表示)。
		* 保存→再 cook のリロード(RefreshMesh)で破棄され cooked 表示へ戻る。空 = コリジョン無し表示。
		*/
		void SetCollisionOverride(std::vector<float> pointsXyz, std::vector<uint32_t> hullPointCounts,
			std::vector<uint32_t> indices, std::vector<uint32_t> hullIndexCounts);

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowingMesh(const Guid& meshGuid) const;

		/** 表示中メッシュを新世代へ再解決する(保存→再 cook 後。カメラは動かさない)。 */
		void RefreshMesh();
		[[nodiscard]] bool HasEnvironmentMap() const;

		/**
		* cooked TextureCube アセット(TextureCubeAsset)を環境ソースにする(ファイル直読みより優先)。
		* 非同期ロード → Ready フレームで bridge が GPU cube 化し SkyLight へ結線(Update がポーリング)。
		* パス登録は供給側の責務(エディタの RegisterAssetPath / asset.registerfile)。
		*/
		void ShowEnvironmentCube(const Guid& cubeGuid);

		void UpdateAndDraw(float deltaSeconds); // PreRender: カメラ更新+ロード完了反映+draw item 発行
		void DetachInput();                     // teardown 前段: listener(生ポインタ)を外す

	private:
		struct State; // 窓/adapter/scene/client/controller の実体(ZnUi 依存をヘッダに漏らさない)
		void EnsureState();

		/** UI レイアウトの面を外し、マウスを orbit へ戻す(他の型の Show* と窓の Hide が呼ぶ)。 */
		void HideUiLayout();

		/** ビューポートの左クリック(ドラッグでない)→ カメラレイでボーンをピックする。 */
		void HandleViewportClick(float x, float y);

		/** UI レイアウトプレビュー中の左ボタン操作(押下 / 押したままの移動 / 離す)。選択とドラッグ移動。 */
		// Down/Up = 左ボタン(選択とドラッグ移動)、PanDown/PanUp = 中・右ボタン(表示のパン)、Move = どちらの途中も。
		enum class UiLayoutPointer : uint8_t { Down, Move, Up, PanDown, PanUp };
		void HandleUiLayoutPointer(UiLayoutPointer kind, float x, float y);
		void HandleUiLayoutWheel(float steps, float x, float y);
		void HandleUiLayoutContextMenu(float x, float y);
		/** true = 表示操作のキーとして使った(F = 全体を収める、1 = 100%)。 */
		bool HandleUiLayoutKey(Key key);

		/**
		* この窓の ImGui フレーム内で呼ばれる描画フック(UiRenderer::SetWindowImGuiDraw に登録)。
		* メッシュ統計を左上へ出す。値は UpdateAndDraw が掴んだスナップショットを読むだけ。
		*/
		static void DrawImGuiOverlay(ImGuiContext* context, void* user);

		/** 上記フックを窓から外す(窓はセッションより長生きするので破棄/teardown で必ず呼ぶ)。 */
		void ClearImGuiOverlay();

		RenderSystem& _renderSystem;
		ResourceManager& _resources;
		ViewportContextRegistry& _viewports;
		std::unique_ptr<State> _state;
	};
}
