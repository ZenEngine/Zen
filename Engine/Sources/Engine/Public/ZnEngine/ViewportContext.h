#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnEngine/CameraState.h> // CapturedView が値で持つ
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
		* テンポラル履歴の世代。InvalidateTemporalHistory() で進み、描画入力(FrameViewInput::historyEpoch → RenderView::HistoryKey())
		* 経由で前フレームの視点行列・全履歴テクスチャ(TAA/SSR/雲/霧/DOF/Hi-Z)・露出適応が同じ世代で一括無効化される
		* (行列だけ無効にして色履歴が残る、という分離事故を構造的に防ぐ)。
		* 前フレームの視点行列そのものは描画側の状態(ViewState::viewMatrices)で、ここには置かない = 描画がゲーム側へ書かない。
		*/
		struct ViewHistory final
		{
			uint32_t epoch{ 1 };
		};

		/**
		* **描画入力のスナップショット**(同期点で確定する値コピー)。描画(RenderViewport)はこれだけを読み、
		* client 所有の CameraState や Settings() の生状態を描画中に覗かない = sim と描画を重ねても
		* 「このフレームをどの視点・どの設定で描くか」が描画の途中で動かない。
		* 出力寸法(Viewport)と履歴の世代(ViewHistory)は含めない: フレームパケットを組み立てる側(フレーム駆動側)が
		* draw item の寸法へ追従させた後の値を FrameViewInput へ写す。
		*/
		struct CapturedView final
		{
			bool valid{ false };           // 一度でも Capture されたか
			bool hasCamera{ false };       // camera 未設定の viewport(寸法だけの view)
			CameraState camera{};
			RenderScene* scene{ nullptr };
			uint64_t frameCount{ 0 };      // Capture 時点の Engine フレーム番号(鮮度判定にも使う)
			double timeSeconds{ 0.0 };
			RenderViewSettings settings{};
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
		* 今の camera / scene / 設定 / 時刻を描画入力として確定する。フレーム駆動側が**同期点**
		* (全位相の更新より後・描画発行より前。EngineLoop は SetFrameCount より後)で全 viewport に 1 回呼ぶ。
		*/
		void CaptureView()
		{
			_capturedView.valid = true;
			_capturedView.hasCamera = _camera != nullptr;
			if (_camera != nullptr)
			{
				_capturedView.camera = *_camera;
			}
			_capturedView.scene = _scene;
			_capturedView.frameCount = _frameCount;
			_capturedView.timeSeconds = _timeSeconds;
			_capturedView.settings = _settings;
		}

		/** 今フレームの描画入力が確定済みか(未確定で描くのはフレーム駆動側の Capture 漏れ)。 */
		[[nodiscard]] bool IsCapturedViewCurrent() const noexcept
		{
			return _capturedView.valid && _capturedView.frameCount == _frameCount;
		}
		[[nodiscard]] const CapturedView& GetCapturedView() const noexcept { return _capturedView; }

	private:
		ViewportId _id{};
		Viewport _viewport{};
		const CameraState* _camera{ nullptr };
		RenderScene* _scene{ nullptr };
		uint64_t _frameCount{ 0 };
		double _timeSeconds{ 0.0 };
		ViewHistory _history{};
		RenderViewSettings _settings{};
		CapturedView _capturedView{};
		uint32_t _consumedCameraDiscontinuity{ 0 }; // ConsumeCameraDiscontinuity が最後に受けた番号
	};
}
