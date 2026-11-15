#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnEngine/CameraState.h> // 最後に描画へ渡した視点を値で持つ
#include <ZnEngine/Viewport.h>
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <cstdint>

namespace zen
{
	class RenderScene;

	/**
	* ビューポートの「視点記述子」: `ViewportId` + 出力(`Viewport` サイズ) + 視点(`CameraState*`, client 所有)
	* + 描画対象(`RenderScene*`)。**「何をどこから描くか」だけを持ち、「どう描くか」(技術/PSO=RenderSystem)は
	* 持たない**(描画は `RenderViewport` が RenderSystem を受けて行い、feature は `RenderScene` が担当)。
	* レジストリ(dod::slot_map)が所有する。
	*/
	class ViewportContext final
	{
	public:
		/**
		* テンポラル履歴の世代。InvalidateTemporalHistory() で進み、描画入力(ViewFramePacket::historyEpoch → RenderView::HistoryKey())
		* 経由で前フレームの視点行列・全履歴テクスチャ(TAA/SSR/雲/霧/DOF/Hi-Z)・露出適応が同じ世代で一括無効化される
		* (行列だけ無効にして色履歴が残る、という分離事故を構造的に防ぐ)。
		* 前フレームの視点行列そのものは描画側の状態(ViewState::viewMatrices)で、ここには置かない = 描画がゲーム側へ書かない。
		*/
		struct ViewHistory final
		{
			uint32_t epoch{ 1 };
		};

		ViewportContext() = default;

		void SetId(ViewportId id) { _id = id; }
		[[nodiscard]] ViewportId Id() const { return _id; }

		[[nodiscard]] Viewport& GetViewport() { return _viewport; }
		[[nodiscard]] const Viewport& GetViewport() const { return _viewport; }

		/** 視点状態(client 所有)を関連付ける。RenderView は描画時に RenderViewport が生成する。 */
		void SetCamera(const CameraState* camera) { _camera = camera; }
		[[nodiscard]] const CameraState* Camera() const { return _camera; }

		/** 描画対象のシーンを関連付ける(所有しない)。別シーンへの差し替え(Play 切替・サムネイル型切替)は履歴を無効化する。 */
		void SetScene(RenderScene* scene)
		{
			if (_scene != scene)
			{
				InvalidateTemporalHistory();
			}
			_scene = scene;
		}

		/**
		* テンポラル履歴を一括無効化する(カメラカット・リサイズ・シーン差し替え・ジョブ切替)。
		* 世代を進める。前フレーム行列・色履歴・露出は次の描画で世代差を見て自動的に捨てる。
		*/
		void InvalidateTemporalHistory()
		{
			++_history.epoch;
		}
		/**
		* 視点の不連続の通し番号(IViewportClient::CameraDiscontinuitySerial / CameraFrame::discontinuitySerial)を
		* 消費する。最後に消費した値と違えば一度だけ InvalidateTemporalHistory する(同じ番号の再通知は無視)。
		* 出力(viewport)ごとに自分の消費位置を持つ=同じ View を複数の出力が読んでも各自一度ずつ切れる。
		*/
		void ConsumeCameraDiscontinuity(const uint32_t serial)
		{
			if (serial != _consumedCameraDiscontinuity)
			{
				_consumedCameraDiscontinuity = serial;
				InvalidateTemporalHistory();
			}
		}
		[[nodiscard]] RenderScene* Scene() const { return _scene; }

		/** Engine のフレーム番号(EngineLoop::Tick が毎フレーム描画前に書き込む)。履歴のパリティ/ノイズ index 用。 */
		void SetFrameCount(uint64_t frameCount) { _frameCount = frameCount; }
		[[nodiscard]] uint64_t FrameCount() const { return _frameCount; }

		/** Engine の経過時間 秒(EngineLoop::Tick が FrameCount と同時に書き込む)。マテリアルの Time ノード用。 */
		void SetTimeSeconds(double timeSeconds) { _timeSeconds = timeSeconds; }
		[[nodiscard]] float TimeSeconds() const { return static_cast<float>(_timeSeconds); }
		/** double の経過時間(海洋の dt 差分など、float の ulp(1h で 0.24ms・8h で 2ms)が見える用途)。 */
		[[nodiscard]] double TimeSecondsPrecise() const { return _timeSeconds; }

		/** テンポラル履歴の世代(書くのは InvalidateTemporalHistory だけ)。 */
		[[nodiscard]] const ViewHistory& History() const { return _history; }

		/**
		* view 単位の永続的な描画設定(ViewMode/露出)。**ここが所有者**: 結線層(RenderViewport)が
		* 毎フレーム RenderView へコピーし、パイプラインは読むだけ。エディタ/ツールはこれを書き換える
		* (グローバル CVar を汚さない)。
		*/
		[[nodiscard]] RenderViewSettings& Settings() { return _settings; }
		[[nodiscard]] const RenderViewSettings& Settings() const { return _settings; }

		/**
		* **最後に描画へ渡した視点**(ゲーム側の控え)。フレーム駆動側が Extract で ViewFramePacket へ視点を写したときに記録する。
		* 用途 = 「いま画面に出ている絵と同じカメラ」で解きたい入力処理(編集ハンドルの当たり判定など)。
		* 描画はこれを読まない(描画が読むのは ViewFramePacket だけ)。camera 未設定の view を渡したら「無し」になる。
		*/
		void NoteSubmittedCamera(const CameraState* camera)
		{
			_hasSubmittedCamera = camera != nullptr;
			if (camera != nullptr)
			{
				_submittedCamera = *camera;
			}
		}
		/** 最後に描画へ渡した視点(まだ渡していない / camera 未設定なら null)。 */
		[[nodiscard]] const CameraState* SubmittedCamera() const noexcept
		{
			return _hasSubmittedCamera ? &_submittedCamera : nullptr;
		}

	private:
		ViewportId _id{};
		Viewport _viewport{};
		const CameraState* _camera{ nullptr };
		RenderScene* _scene{ nullptr };
		uint64_t _frameCount{ 0 };
		double _timeSeconds{ 0.0 };
		ViewHistory _history{};
		RenderViewSettings _settings{};
		CameraState _submittedCamera{};     // 最後に描画へ渡した視点(NoteSubmittedCamera)
		bool _hasSubmittedCamera{ false };
		uint32_t _consumedCameraDiscontinuity{ 0 }; // ConsumeCameraDiscontinuity が最後に受けた番号
	};
}
