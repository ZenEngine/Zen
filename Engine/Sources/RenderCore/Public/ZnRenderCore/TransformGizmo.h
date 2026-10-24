#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <cstdint>

namespace zen
{
	/** ギズモのハンドル種別(None=非ホバー)。Plane* は法線軸で命名(PlaneYZ=法線X)。 */
	enum class GizmoHandle : uint8_t
	{
		None,
		AxisX,
		AxisY,
		AxisZ,
		PlaneYZ, // 法線 X
		PlaneZX, // 法線 Y
		PlaneXY, // 法線 Z
		Screen,  // カメラ正対の自由移動(ビュー平面拘束)
	};

	/** ギズモ軸の座標系。Local はターゲットの回転を軸に使う。 */
	enum class GizmoSpace : uint8_t
	{
		World,
		Local,
	};

	/** ギズモの操作モード(選択/移動/回転/スケール)。ビューポートの Q/W/E/R で切り替える。
	* 値は GizmoStateMsg の mode バイトそのもの(既存値は不変=ワイヤ互換で Select を末尾追加)。 */
	enum class GizmoMode : uint8_t
	{
		Translate,
		Rotate,
		Scale,
		Select, // ギズモ非表示・非インタラクション(ハンドルがクリックを奪わない=素の選択のみ)
	};

	/** Update に渡す view 情報(1 フレームぶん)。TransformGizmo::MakeFrameView が RenderView から組み立てる。 */
	struct GizmoFrameView final
	{
		Matrix44f viewProj{ Matrix44f::Identity };    // world→clip
		Matrix44f invViewProj{ Matrix44f::Identity }; // clip→world(マウスレイ復元用)
		Vector3f cameraPos{};
		Vector3f cameraForward{ 0.0f, 0.0f, -1.0f }; // 視線(正規化・ワールド)。正射影の視線/レイ方向に使う
		float viewportWidth{ 0.0f };
		float viewportHeight{ 0.0f };
		float projScaleY{ 1.0f }; // viewToClip の m[1][1](透視 = cot(fovY/2) / 正射影 = 1/halfHeight)。画面一定サイズ換算用
		bool orthographic{ false }; // 正射影(w=1): 画面サイズは距離不変・マウスレイは画素ごとの平行レイ
	};

	/**
	* 描画入力として公開するギズモの見た目(値コピー)。GizmoPass はこれだけを読む = 入力で動き続ける
	* ギズモ本体(ターゲット/ホバー/ドラッグ)を描画中に覗かない。
	*/
	struct GizmoDrawState final
	{
		bool visible{ false };        // 表示中かつ Select 以外(描くものがある)
		GizmoMode mode{ GizmoMode::Translate };
		uint64_t activeViewId{ 0 };   // 担当 view(0 = 制限なし)
		Vector3f position{};
		float worldSize{ 0.0f };
		Vector3f axes[3]{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
		float axisFade[3]{ 1.0f, 1.0f, 1.0f };
		float planeFade[3]{ 1.0f, 1.0f, 1.0f };
		GizmoHandle hover{ GizmoHandle::None };
		GizmoHandle active{ GizmoHandle::None };
	};

	class RenderView;

	/**
	* 移動(translate)ギズモの状態機械 + インタラクション数学(CPU のみ・device 非依存)。**グローバルサービス**
	* (DebugDrawQueue と同じ配置理由: 入力の生産者 EditorRuntime と描画の消費者 Renderer の共通最下層が RenderCore)。
	*
	* - 入力(viewport client): <see cref="SetPointer"/> / <see cref="BeginPress"/> / <see cref="EndPress"/>
	* - 毎フレーム(ゲーム側 = フレーム駆動側): <see cref="Update"/> が画面一定サイズ・ホバー・ドラッグを解決して
	*   位置を進め、<see cref="PublishDrawState"/> が見た目を描画入力として公開する
	* - 描画(GizmoPass): 公開済みの <see cref="GizmoDrawState"/> だけを読んでハンドルメッシュをテッセレートする
	*
	* ピッキングは解析(軸=スクリーン距離、平面=レイ交差)。ハンドルは形状既知の少数プリミティブなので
	* GPU ID バッファより低遅延・高精度(ID バッファはシーンオブジェクト選択で導入予定)。
	* Entity/選択モデルとは未結合: ターゲットは自前の position/rotation(結合層が後で Set/Get する)。単一スレッド前提。
	*/
	class ZNRENDERCORE_API TransformGizmo final
	{
	public:
		// ハンドル形状の比率(WorldSize() 倍でワールド寸法)。描画(GizmoPass)と共有する単一の真実。
		// 細い軸 + スリムな鏃のプロポーション。
		static constexpr float kScreenSizePx{ 90.0f };  // 軸の全長を画面上この px に保つ
		static constexpr float kShaftStart{ 0.20f };
		static constexpr float kShaftEnd{ 0.82f };
		static constexpr float kShaftRadius{ 0.012f };
		static constexpr float kHeadRadius{ 0.045f };
		static constexpr float kHeadEnd{ 1.0f };
		static constexpr float kPlaneMin{ 0.33f };
		static constexpr float kPlaneMax{ 0.57f };
		static constexpr float kCenterRadius{ 0.11f };
		static constexpr float kRingRadius{ 0.88f };    // 回転リングの半径(WorldSize 比)
		static constexpr float kScaleHeadHalf{ 0.05f }; // スケールの立方体ヘッドの半辺(WorldSize 比)

		[[nodiscard]] static TransformGizmo& Get() noexcept;

		//--- ターゲット(Entity 非結合の自前 transform。結合層が置き換える)
		void SetVisible(bool visible) noexcept { _visible = visible; }
		[[nodiscard]] bool IsVisible() const noexcept { return _visible; }
		/**
		* ギズモを担当する view(ViewportId.raw)。グローバル単一状態のため、複数ペイン(4 分割等)では
		* **フォーカス中の 1 view だけ**が Update/描画/ピックを行う(全ペインが Update すると視点が毎フレーム
		* 入れ替わり壊れる)。0 = 制限なし(単一ビューポート構成の既定互換)。EngineLoop が毎フレーム
		* フォーカス viewport を書く。
		*/
		void SetActiveViewId(uint64_t viewId) noexcept { _activeViewId = viewId; }
		[[nodiscard]] uint64_t ActiveViewId() const noexcept { return _activeViewId; }
		void SetPosition(const Vector3f& position) noexcept { _position = position; }
		[[nodiscard]] const Vector3f& Position() const noexcept { return _position; }
		void SetRotation(const Quaternion& rotation) noexcept { _rotation = rotation; }
		[[nodiscard]] const Quaternion& Rotation() const noexcept { return _rotation; }
		void SetScale(const Vector3f& scale) noexcept { _scale = scale; }
		[[nodiscard]] const Vector3f& Scale() const noexcept { return _scale; }
		/** 軸空間(World/Local)。ドラッグ中の切り替えは無視する(拘束軸が変わると破綻するため)。 */
		void SetSpace(GizmoSpace space) noexcept
		{
			if (!_dragging)
			{
				_space = space;
			}
		}
		[[nodiscard]] GizmoSpace Space() const noexcept { return _space; }

		/** 操作モード(移動/回転/スケール)。ドラッグ中の切り替えは無視する(拘束が壊れるため)。 */
		void SetMode(GizmoMode mode) noexcept
		{
			if (!_dragging)
			{
				_mode = mode;
			}
		}
		[[nodiscard]] GizmoMode Mode() const noexcept { return _mode; }

		//--- 入力(生産者: viewport client。座標はビューポートのピクセル)
		void SetPointer(float x, float y) noexcept
		{
			_pointerX = x;
			_pointerY = y;
			_pointerValid = true;
		}

		/** LMB 押下。ホバー中なら押下を受理して true(呼び出し側はカメラへ渡さない)。実際のドラッグ開始は次の Update。 */
		[[nodiscard]] bool BeginPress() noexcept;

		/** LMB 解放。ドラッグ/押下待ちを終了する。 */
		void EndPress() noexcept;

		[[nodiscard]] bool IsDragging() const noexcept { return _dragging; }

		//--- 毎フレーム(ゲーム側: フレーム駆動側が担当 view の視点で 1 回呼ぶ。描画パスからは呼ばない =
		//    ホバー/ドラッグの解決は入力処理であって描画ではない)
		void Update(const GizmoFrameView& view);

		/** 担当 view の RenderView(ジッタ注入前)から Update 用の view 情報を組む(出力解像度 = マウス座標系)。 */
		[[nodiscard]] static GizmoFrameView MakeFrameView(const RenderView& view);

		/**
		* Update 後の見た目を描画入力として公開する(同期点で 1 回。GizmoPass は <see cref="PublishedDrawState"/> を読む)。
		* (アクセサ名に DrawState は使えない: Win32 の DrawState マクロが DrawStateW へ置換する)
		*/
		void PublishDrawState() noexcept;
		[[nodiscard]] const GizmoDrawState& PublishedDrawState() const noexcept { return _drawState; }

		/**
		* モニタDPI倍率(96dpi=1.0)。画面一定サイズ(kScreenSizePx)とピック閾値の両方に掛かる —
		* 高DPIでギズモが見た目も当たり判定も縮むのを防ぐ。供給元はウィンドウを知る層(EngineLoop)。
		*/
		void SetDpiScale(float scale) noexcept { _dpiScale = scale > 0.1f ? scale : 1.0f; }
		[[nodiscard]] float DpiScale() const noexcept { return _dpiScale; }

		//--- 画面上の当たり判定の共有数学(ギズモ以外のビューポートハンドル = スプラインの点などが使う)
		/** world → viewport px(出力解像度 = マウス座標系)。カメラ背後は false。 */
		[[nodiscard]] static bool ProjectToScreen(const GizmoFrameView& view, const Vector3f& world, float& outX, float& outY) noexcept;
		/** world の位置で「画面上 1px」が占めるワールド長(透視 = 距離比例 / 正射影 = 一定)。 */
		[[nodiscard]] static float WorldPerPixel(const GizmoFrameView& view, const Vector3f& world) noexcept;

		//--- 描画用アクセサ(Update 後に有効)
		[[nodiscard]] float WorldSize() const noexcept { return _worldSize; }
		[[nodiscard]] const Vector3f& Axis(uint32_t index) const noexcept { return _axes[index]; }
		[[nodiscard]] float AxisFade(uint32_t index) const noexcept { return _axisFade[index]; }
		[[nodiscard]] float PlaneFade(uint32_t index) const noexcept { return _planeFade[index]; }
		[[nodiscard]] GizmoHandle HoverHandle() const noexcept { return _hover; }
		[[nodiscard]] GizmoHandle ActiveHandle() const noexcept { return _dragging ? _active : GizmoHandle::None; }

	private:
		TransformGizmo() = default;

		// rayOrigin/rayDir = マウス位置のワールドレイ(透視 = カメラ位置から / 正射影 = 画素ごとの平行レイ)。
		void ResolveHover(const GizmoFrameView& view, const Vector3f& rayOrigin, const Vector3f& rayDir);
		void BeginDrag(const GizmoFrameView& view, const Vector3f& rayOrigin, const Vector3f& rayDir);
		void ApplyDrag(const GizmoFrameView& view, const Vector3f& rayOrigin, const Vector3f& rayDir);

		//--- ターゲット
		Vector3f _position{};
		Quaternion _rotation{ Quaternion::Identity };
		Vector3f _scale{ 1.0f, 1.0f, 1.0f };
		GizmoSpace _space{ GizmoSpace::World };
		GizmoMode _mode{ GizmoMode::Translate };
		bool _visible{ false };
		uint64_t _activeViewId{ 0 }; // 担当 view(ViewportId.raw)。0 = 制限なし(単一 viewport 互換)

		//--- 入力状態
		float _pointerX{ 0.0f };
		float _pointerY{ 0.0f };
		bool _pointerValid{ false };
		bool _pressPending{ false };

		float _dpiScale{ 1.0f }; // SetDpiScale で供給(既定 1 = 96dpi)

		//--- Update が導出するフレーム状態
		float _worldSize{ 0.0f };
		Vector3f _axes[3]{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
		float _axisFade[3]{ 1.0f, 1.0f, 1.0f };
		float _planeFade[3]{ 1.0f, 1.0f, 1.0f };
		GizmoHandle _hover{ GizmoHandle::None };

		//--- ドラッグ状態
		GizmoHandle _active{ GizmoHandle::None };
		bool _dragging{ false };
		Vector3f _dragStartPos{};    // ドラッグ開始時のギズモ位置
		Vector3f _dragAxis{};        // Axis*: 拘束軸(ワールド。回転はリング法線)
		float _dragStartParam{ 0.0f }; // Axis*: 開始時の軸ライン上パラメータ
		Vector3f _dragPlaneNormal{}; // Plane*/Screen: 拘束平面の法線
		Vector3f _dragStartHit{};    // Plane*/Screen: 開始時の平面ヒット点
		Quaternion _dragStartRotation{ Quaternion::Identity }; // Rotate: 開始時の回転
		Vector3f _dragStartVector{}; // Rotate: 開始時の中心→ヒット方向(正規化)
		Vector3f _dragStartScale{ 1.0f, 1.0f, 1.0f }; // Scale: 開始時のスケール
		float _dragStartDistance{ 0.0f };              // Scale(uniform): 開始時の中心→ヒット距離

		GizmoDrawState _drawState{}; // PublishDrawState のコピー先(描画側が読む)
	};
}
