#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnEngine/CameraState.h> // 最後に描画へ渡した視点を値で持つ
#include <ZnEngine/IViewportClient.h> // 視点を答える client(Camera() / CameraCutSerial())
#include <ZnEngine/Viewport.h>
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace zen
{
	class RenderScene;
	class PostProcessSnapshot; // Renderer の型(Engine は中身を知らない。持ち主とフレーム駆動側だけが触る)

	/** view の絵の読み戻し(撮影)の結果。BGRA8(sRGB エンコード済みの最終カラー)。行は rowPitchInBytes ごと。 */
	struct ViewportCaptureResult final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		uint32_t rowPitchInBytes{ 0 };
		std::vector<std::byte> pixels{}; // rowPitch × height
	};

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

		/**
		* この viewport の**視点を答える client** を関連付ける(null = 視点なし = 寸法だけの view)。
		* 視点の持ち主は client(IViewportClient が CameraState を持ち、入力と毎フレームの更新で動かす)。viewport は視点の値も、
		* 値へのポインタも持たない: 要る時に client に聞く(Camera())。フレーム駆動側は Extract で、視点とカメラカットの番号を
		* 同じ client から読んで ViewFramePacket へ写す(ViewClient()->CameraCutSerial() → ConsumeCameraCut、Camera())。
		* 1 つの client を複数の viewport が指してよい(同じ視点を別の出力へ出す)。play / stop で視点の主が替わる時は、ここを付け替える。
		* 所有しない: client は viewport より長く生かすか、先に SetViewClient(nullptr) する(持ち主は先に viewport を消す)。
		*/
		void SetViewClient(const IViewportClient* client) { _viewClient = client; }
		[[nodiscard]] const IViewportClient* ViewClient() const { return _viewClient; }
		/** 今の視点(client に聞く。client が無ければ null)。返るのは client の値への参照で、viewport は写しを持たない。 */
		[[nodiscard]] const CameraState* Camera() const { return _viewClient != nullptr ? &_viewClient->Camera() : nullptr; }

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
		* カメラカット(視点の不連続。テレポートを含む)の通し番号(IViewportClient::CameraCutSerial / CameraFrame::cameraCutSerial)を
		* 消費する。最後に消費した値と違えば一度だけ InvalidateTemporalHistory する(同じ番号の再通知は無視)。
		* 出力(viewport)ごとに自分の消費位置を持つ=同じ View を複数の出力が読んでも各自一度ずつ切れる。
		*/
		void ConsumeCameraCut(const uint32_t serial)
		{
			if (serial != _consumedCameraCut)
			{
				_consumedCameraCut = serial;
				InvalidateTemporalHistory();
			}
		}
		[[nodiscard]] RenderScene* Scene() const { return _scene; }

		/**
		* この view のポストプロセスの基底(Override 付きの Params。例: プレビューの固定露出)を関連付ける(null = 基底なし)。
		* 値は view の持ち主と共有する(shared_ptr): 持ち主が先に消えても、viewport が指している間は値が生きる = 寿命の約束を
		* 呼び手に負わせない。Engine は Renderer の型の中身を知らないので、値そのものは持てない。
		* **真実は持ち主の値**: フレーム駆動側が Extract で毎フレーム PostProcessFramePacket へ値を写し、描画はその写しだけを読む
		* (描画側は基底を持ち越さない)。持ち主は好きな時に値を書き換えてよい(次の Extract から効く)。
		*/
		void SetPostProcessBase(std::shared_ptr<const PostProcessSnapshot> base) { _postProcessBase = std::move(base); }
		[[nodiscard]] const PostProcessSnapshot* PostProcessBase() const { return _postProcessBase.get(); }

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

		// ---- 描画への要求と、その結果(ゲーム側の置き場はここ 1 か所。viewport と同じ寿命)----
		// 要求: ゲーム側のコードが RequestXxx で置く → フレーム駆動側が Extract で TakeXxxRequest し、要求のフレームパケットへ移す。
		// 結果: 描画側が回収した物を、フレーム駆動側が描画の走っていない 1 点で DeliverXxx する → 要求した側が TryTakeXxx で受け取る。
		// viewport を閉じると、未処理の要求も受け取っていない結果も一緒に消える(閉じた後に届いた結果は配り先が無く捨てられる)。

		/** GPU ピックを要求する(座標は出力解像度のピクセル)。まだ Extract に引き取られていない要求は後勝ち。 */
		void RequestPick(const uint32_t x, const uint32_t y) noexcept
		{
			_hasPickRequest = true;
			_pickRequestX = x;
			_pickRequestY = y;
		}
		/** 未処理のピック要求を取り出す(フレーム駆動側。true = outX / outY 有効。要求は消える)。 */
		[[nodiscard]] bool TakePickRequest(uint32_t& outX, uint32_t& outY) noexcept
		{
			if (!_hasPickRequest)
			{
				return false;
			}
			_hasPickRequest = false;
			outX = _pickRequestX;
			outY = _pickRequestY;
			return true;
		}
		/** ピックの結果を置く(フレーム駆動側)。受け取り手のいない結果は溜め込まない(古い順に捨てる)。 */
		void DeliverPickResult(const uint32_t pickingId)
		{
			if (_pickResults.size() >= kMaxPendingResults)
			{
				_pickResults.erase(_pickResults.begin());
			}
			_pickResults.push_back(pickingId);
		}
		/** 完了したピックの結果を 1 件取り出す(true = outPickingId 有効。0 = 何もない場所)。届いた順。 */
		[[nodiscard]] bool TryTakePickResult(uint32_t& outPickingId)
		{
			if (_pickResults.empty())
			{
				return false;
			}
			outPickingId = _pickResults.front();
			_pickResults.erase(_pickResults.begin());
			return true;
		}

		/**
		* この view の絵の読み戻し(撮影)を要求する。次のフレームで 1 回描いて読み戻す(窓に出ていない view も描く)。
		* 受け取っていない結果がある間は要求しない(受け取るまで出し直さない)。読み戻し中の同じ view への要求は描画側が無視する。
		*/
		void RequestCapture() noexcept
		{
			if (_captureResults.empty())
			{
				_hasCaptureRequest = true;
			}
		}
		/** 未処理の撮影の要求を取り出す(フレーム駆動側。true = 要求あり。要求は消える)。 */
		[[nodiscard]] bool TakeCaptureRequest() noexcept
		{
			const bool requested{ _hasCaptureRequest };
			_hasCaptureRequest = false;
			return requested;
		}
		/** 撮影の結果を置く(フレーム駆動側)。受け取り手のいない結果は溜め込まない(古い順に捨てる)。 */
		void DeliverCapture(ViewportCaptureResult&& result)
		{
			if (_captureResults.size() >= kMaxPendingResults)
			{
				_captureResults.erase(_captureResults.begin());
			}
			_captureResults.push_back(std::move(result));
		}
		/** 完了した撮影の結果を 1 件取り出す(true = out 有効。GPU の完了待ちの間は false)。届いた順。 */
		[[nodiscard]] bool TryTakeCapture(ViewportCaptureResult& out)
		{
			if (_captureResults.empty())
			{
				return false;
			}
			out = std::move(_captureResults.front());
			_captureResults.erase(_captureResults.begin());
			return true;
		}

	private:
		ViewportId _id{};
		Viewport _viewport{};
		const IViewportClient* _viewClient{ nullptr }; // 視点を答える client(所有しない。SetViewClient)
		RenderScene* _scene{ nullptr };
		std::shared_ptr<const PostProcessSnapshot> _postProcessBase{}; // view の持ち主と共有(SetPostProcessBase)
		uint64_t _frameCount{ 0 };
		double _timeSeconds{ 0.0 };
		ViewHistory _history{};
		RenderViewSettings _settings{};
		CameraState _submittedCamera{};     // 最後に描画へ渡した視点(NoteSubmittedCamera)
		bool _hasSubmittedCamera{ false };
		uint32_t _consumedCameraCut{ 0 }; // ConsumeCameraCut が最後に受けた番号

		// 描画への要求(Extract が引き取るまで)と、届いた結果(要求した側が受け取るまで)。
		static constexpr size_t kMaxPendingResults{ 4 };
		bool _hasPickRequest{ false };
		uint32_t _pickRequestX{ 0 };
		uint32_t _pickRequestY{ 0 };
		bool _hasCaptureRequest{ false };
		std::vector<uint32_t> _pickResults{};
		std::vector<ViewportCaptureResult> _captureResults{};
	};
}
