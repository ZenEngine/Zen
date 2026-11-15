#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <type_traits>
#include <vector>

namespace zen
{
	class RenderScene;
	class RenderSystem;

	/**
	* view 1 つぶんの描画入力(viewport ごとに 1 件)。**値だけ**を持つ: 描画(RenderViewport)はこれと描画側の状態
	* (ViewState / パイプライン / RenderScene)だけを読み、ゲーム側の ViewportContext を読まない・書かない。
	* scene は描画側の所有物への参照で、生存は描画側が sceneEpoch で確かめる(破棄済みなら空シーンとして描く)。
	*/
	struct FrameViewInput final
	{
		ViewportId viewport{};          // ViewState とパイプラインのキー
		uint32_t outputWidth{ 0 };      // 出力(合成先の矩形)の寸法。内部解像度は描画側がここから決める
		uint32_t outputHeight{ 0 };
		bool hasCamera{ false };        // false = 寸法だけの view(カメラ未設定)
		CameraState camera{};
		RenderScene* scene{ nullptr };
		uint64_t sceneEpoch{ 0 };       // scene の世代(RenderScene::Epoch。0 = scene なし)
		uint64_t frameCount{ 0 };       // 描画フレーム番号(履歴のパリティ・ノイズの index)
		double timeSeconds{ 0.0 };
		RenderViewSettings settings{};
		/**
		* テンポラル履歴の世代(ViewportContext::InvalidateTemporalHistory で進む)。描画側が持つ前フレームの視点行列
		* (ViewState::viewMatrices)は、この値が前回と違えば無効として扱う。
		*/
		uint32_t historyEpoch{ 0 };
		bool pickRequested{ false };    // GPU ピックの要求(座標は出力解像度のピクセル)
		uint32_t pickX{ 0 };
		uint32_t pickY{ 0 };
		bool captureRequested{ false }; // この view の絵の読み戻しの要求(サムネイル・viewport の撮影)
		/** この view のシーンのデバッグ線(同期点で公開された線分の写し。配列はパケットが持つ。同じシーンの view は同じ配列を指す)。 */
		Span<const DebugLineSegment> debugLines{};
		/** このフレームのギズモの見た目(パケットの FramePacket::gizmo を指す。null = 描かない)。 */
		const GizmoDrawState* gizmo{ nullptr };
	};

	/** scene 1 つぶんの保持型シーンへの変更(結線層が同期点で積んだ所有 packet。§7-4)。 */
	struct FrameSceneUpdate final
	{
		RenderScene* scene{ nullptr }; // 宛先(描画側の所有物。適用の前に生存と世代を確かめる)
		RenderSceneUpdate update{};
	};

	/**
	* **描画フレーム 1 回ぶんの、ゲーム側 → 描画側の受け渡しの入れ物**
	* (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5)。
	* 同期点の後(描画発行の直前)にゲーム側が組み立てて公開し、描画が読み、描画フレームの完了で退役する。
	* 公開後は誰も書かない。配列はパケットのフレーム線形アロケータから取る(trivially destructible のみ)。
	* 今運ぶもの(段 1): view の入力(視点・寸法・ピックとキャプチャの要求・デバッグ線・ギズモ)と、scene の更新(ライト)。
	* 資産系の scene の更新・スキニング・UI は §7-5 の後の段で載せる。
	*/
	struct FramePacket final
	{
		uint64_t packetId{ 0 };     // 公開の連番(1 始まり。0 = 無効)
		uint64_t simFrame{ 0 };     // 組み立てたときの sim のフレーム番号
		double timeSeconds{ 0.0 };
		float deltaSeconds{ 0.0f };
		Span<const FrameViewInput> views{};
		/** 保持型シーンへの変更(積んだ順)。描画の前に適用する(ApplyFrameSceneUpdate)。配列の持ち主は FrameHandoff。 */
		Span<const FrameSceneUpdate> sceneUpdates{};
		GizmoDrawState gizmo{};     // ギズモの見た目(TransformGizmo::PublishDrawState の公開値の写し)

		/** viewport の入力を引く(無ければ null = このフレームは描かない)。 */
		[[nodiscard]] const FrameViewInput* FindView(const ViewportId viewport) const noexcept
		{
			for (const FrameViewInput& view : views)
			{
				if (view.viewport == viewport)
				{
					return &view;
				}
			}
			return nullptr;
		}
	};

	/**
	* フレームパケットの持ち主と位相(組み立て → 公開 → 退役)。フレーム駆動側(EngineLoop)が 1 つ持つ。
	* 重ね方はモデル A(§7-5): 同時に生きるパケットは 1 つ。前のパケットが退役するまで次を組み立てない。
	*  - BeginBuild: 組み立て中のパケットを返す(アロケータをリセット)。公開中のパケットが残っていたら契約違反。
	*  - Publish   : 書き込みを閉じる。以後は Published() で読むだけ。
	*  - Retire    : 描画フレームが完了した(全窓の Execute と EndRenderFrame の後)。LastCompletedPacketId が進む。
	*/
	class ZNRENDERINTEGRATION_API FrameHandoff final
	{
	public:
		FrameHandoff();
		~FrameHandoff();
		FrameHandoff(const FrameHandoff&) = delete;
		FrameHandoff& operator=(const FrameHandoff&) = delete;

		[[nodiscard]] FramePacket& BeginBuild(uint64_t simFrame, double timeSeconds, float deltaSeconds);

		/** 組み立て中のパケットのアロケータから未初期化の T 配列を取る(寿命 = パケットの退役まで)。 */
		template<class T>
		[[nodiscard]] Span<T> AllocateArray(const size_t count)
		{
			static_assert(std::is_trivially_destructible_v<T>, "パケットの配列は trivially destructible のみ(デストラクタを呼ばない)");
			if (count == 0)
			{
				return {};
			}
			return Span<T>{ static_cast<T*>(Allocate(sizeof(T) * count, alignof(T))), count };
		}

		/** 組み立て中のパケットへ scene の更新を足す(積んだ順に適用される)。 */
		void AddSceneUpdate(RenderScene* scene, RenderSceneUpdate&& update);

		void Publish();
		/** 公開済みのパケット(組み立て中・退役後は null)。 */
		[[nodiscard]] const FramePacket* Published() const noexcept;
		void Retire();

		/** 最後に退役したパケットの連番(0 = まだ無い)。「パケット X を描画が使い終えたか」の判定に使う。 */
		[[nodiscard]] uint64_t LastCompletedPacketId() const noexcept { return _lastCompletedPacketId; }
		/** いまのパケットがアロケータから取ったバイト数(統計用)。 */
		[[nodiscard]] size_t AllocatedBytes() const noexcept { return _allocatedBytes; }

	private:
		enum class Phase : uint8_t
		{
			Idle,      // パケットなし(初期 / 退役後)
			Building,  // BeginBuild 〜 Publish
			Published, // Publish 〜 Retire
		};

		[[nodiscard]] void* Allocate(size_t bytes, size_t alignment);

		std::pmr::monotonic_buffer_resource _memory;
		FramePacket _packet{};
		std::vector<FrameSceneUpdate> _sceneUpdates{}; // 所有データ(vector を持つ)なので線形アロケータには置かない
		Phase _phase{ Phase::Idle };
		uint64_t _nextPacketId{ 1 };
		uint64_t _lastCompletedPacketId{ 0 };
		size_t _allocatedBytes{ 0 };
	};

	/**
	* パケットの scene の更新 1 件を保持型シーンへ適用する(描画側の仕事。今は公開の直後に同じスレッドで呼ぶ。重ねる段では
	* 描画の連鎖の先頭)。宛先の scene が破棄済み / 世代違いなら rejected を返す(破棄済みの scene には触らない)。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API RenderSceneUpdateResult ApplyFrameSceneUpdate(
		const RenderSystem& system, const FrameSceneUpdate& sceneUpdate);
}
