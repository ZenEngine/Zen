#pragma once

#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/DebugDraw.h> // DebugLineSegment
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TemporalHistoryKey.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Misc/StringId.h>

#include <cstdint>

namespace zen
{
	//--- ビューの行列から値を取り出す関数 ---
	//
	// 行列は列優先で、列ベクトルに左から掛ける。行列を float の配列へ写して添字で読まないこと。
	// worldToView は、回転と平行移動だけの行列を前提にする。

	/** ワールドからビューへの行列を受け取り、カメラのワールド位置を返します */
	inline Vector3f CameraPositionFromWorldToView(const Matrix44f& worldToView)
	{
		// 位置は、回転の転置を平行移動に掛けて符号を反転したもの。列 0 から 2 が回転、列 3 が平行移動。
		const Vector4f t{ worldToView.GetColumn(3) };
		const auto dotWithTranslation = [&t](const Vector4f& column)
		{
			return column.GetX() * t.GetX() + column.GetY() * t.GetY() + column.GetZ() * t.GetZ();
		};
		return Vector3f{
			-dotWithTranslation(worldToView.GetColumn(0)),
			-dotWithTranslation(worldToView.GetColumn(1)),
			-dotWithTranslation(worldToView.GetColumn(2)) };
	}

	/** ワールドからビューへの行列を受け取り、カメラの右方向をワールド空間で返します */
	inline Vector3f CameraRightFromWorldToView(const Matrix44f& worldToView)
	{
		return Vector3f{ worldToView.GetColumn(0).GetX(), worldToView.GetColumn(1).GetX(), worldToView.GetColumn(2).GetX() };
	}

	/** ワールドからビューへの行列を受け取り、カメラの上方向をワールド空間で返します */
	inline Vector3f CameraUpFromWorldToView(const Matrix44f& worldToView)
	{
		return Vector3f{ worldToView.GetColumn(0).GetY(), worldToView.GetColumn(1).GetY(), worldToView.GetColumn(2).GetY() };
	}

	/** ワールドからビューへの行列を受け取り、ビューの +Z 軸をワールド空間で返します。右手系なので、視線はこの逆向きです */
	inline Vector3f CameraBackFromWorldToView(const Matrix44f& worldToView)
	{
		return Vector3f{ worldToView.GetColumn(0).GetZ(), worldToView.GetColumn(1).GetZ(), worldToView.GetColumn(2).GetZ() };
	}

	/** ワールドからビューへの行列を受け取り、カメラの視線方向をワールド空間で返します。正規化済みで、ビューの -Z 軸です */
	inline Vector3f CameraForwardFromWorldToView(const Matrix44f& worldToView)
	{
		return -CameraBackFromWorldToView(worldToView);
	}

	/** ビューからクリップへの行列が正射影かどうかを返します */
	inline bool IsOrthographicProjection(const Matrix44f& viewToClip)
	{
		// 正射影では、w の行が z と結び付かない。
		return viewToClip.GetColumn(2).GetW() == 0.0f;
	}

	/** 射影の x 方向の拡大率を取得します。透視では cot(fovX/2)、正射影では 1/halfWidth です */
	inline float ProjectionScaleX(const Matrix44f& viewToClip) { return viewToClip.GetColumn(0).GetX(); }

	/**
	 * 射影の y 方向の拡大率を取得します。透視では cot(fovY/2)、正射影では 1/halfHeight です。
	 * 画面上の大きさを一定に保つ換算に使います
	 */
	inline float ProjectionScaleY(const Matrix44f& viewToClip) { return viewToClip.GetColumn(1).GetY(); }

	/**
	 * クリップ空間の点を受け取り、w で割ったワールド位置を返します
	 *
	 * @param invViewProj     クリップからワールドへの行列
	 * @param x               クリップ空間の x
	 * @param y               クリップ空間の y
	 * @param z               クリップ空間の z
	 * @return                ワールド位置。w が 0 に近い場合はゼロを返し、NaN を出しません
	 */
	inline Vector3f UnprojectClip(const Matrix44f& invViewProj, const float x, const float y, const float z)
	{
		const Vector4f h{ invViewProj * Vector4f{ x, y, z, 1.0f } };
		const float invW{ (Math::Abs(h.GetW()) > 1.0e-12f) ? (1.0f / h.GetW()) : 0.0f };
		return Vector3f{ h.GetX() * invW, h.GetY() * invW, h.GetZ() * invW };
	}

	/**
	 * ワールドの点を受け取り、ビューポート上のピクセル位置を求めます
	 *
	 * @param viewProj        ワールドからクリップへの行列
	 * @param world           ワールドの点
	 * @param viewportWidth   ビューポートの幅。単位はピクセルです
	 * @param viewportHeight  ビューポートの高さ。単位はピクセルです
	 * @param outX            求めた x。左上が原点です
	 * @param outY            求めた y。下向きが正です
	 * @return                点がカメラの背後にある場合は false を返し、outX と outY を書き換えません
	 */
	[[nodiscard]] inline bool ProjectToViewport(const Matrix44f& viewProj, const Vector3f& world,
		const float viewportWidth, const float viewportHeight, float& outX, float& outY)
	{
		const Vector4f clip{ viewProj * Vector4f{ world.GetX(), world.GetY(), world.GetZ(), 1.0f } };
		if (clip.GetW() <= 1.0e-6f)
		{
			return false;
		}
		const float invW{ 1.0f / clip.GetW() };
		outX = (clip.GetX() * invW * 0.5f + 0.5f) * viewportWidth;
		outY = (0.5f - clip.GetY() * invW * 0.5f) * viewportHeight;
		return true;
	}

	/** ワールド空間のレイです */
	struct ViewRay final
	{
		Vector3f origin{};
		Vector3f direction{ 0.0f, 0.0f, -1.0f };
	};

	/**
	 * NDC の位置を受け取り、その位置を通るワールド空間のレイを返します。透視では原点がカメラの位置になります。
	 * 正射影では、原点がカメラを含む平面の上の点に、方向が cameraForward になります
	 *
	 * @param invViewProj     クリップからワールドへの行列
	 * @param cameraPos       カメラのワールド位置
	 * @param cameraForward   カメラの視線方向。透視で方向を求められない場合は、この値を方向に使います
	 * @param orthographic    正射影の場合は true
	 * @param ndcX            NDC の x。-1 から 1 の値です
	 * @param ndcY            NDC の y。-1 から 1 の値で、上向きが正です
	 */
	inline ViewRay ViewRayFromNdc(const Matrix44f& invViewProj, const Vector3f& cameraPos,
		const Vector3f& cameraForward, const bool orthographic, const float ndcX, const float ndcY)
	{
		// reverse-Z なので、近平面は z = 1。
		const Vector3f nearWorld{ UnprojectClip(invViewProj, ndcX, ndcY, 1.0f) };
		if (orthographic)
		{
			// 正射影の近平面はカメラの背後へ大きく張り出すので、近平面の点をそのまま原点にすると float の精度が落ちる。
			// 視軸の成分を落として、カメラを含む平面の上へ移す。レイは平行なので、交差の結果は変わらない。
			const Vector3f offset{ nearWorld - cameraPos };
			return ViewRay{ cameraPos + offset - cameraForward * Vector3f::Dot(offset, cameraForward), cameraForward };
		}
		return ViewRay{ cameraPos, (nearWorld - cameraPos).NormalizedOr(cameraForward) };
	}

	/**
	 * UV の位置を受け取り、その位置を通るワールド空間のレイを返します
	 *
	 * @param invViewProj     クリップからワールドへの行列
	 * @param cameraPos       カメラのワールド位置
	 * @param cameraForward   カメラの視線方向
	 * @param orthographic    正射影の場合は true
	 * @param u               UV の u。左上が原点で、0 から 1 の値です
	 * @param v               UV の v。左上が原点で、0 から 1 の値です
	 */
	inline ViewRay ViewRayFromUv(const Matrix44f& invViewProj, const Vector3f& cameraPos,
		const Vector3f& cameraForward, const bool orthographic, const float u, const float v)
	{
		return ViewRayFromNdc(invViewProj, cameraPos, cameraForward, orthographic, u * 2.0f - 1.0f, 1.0f - v * 2.0f);
	}

	/**
	 * ビューポート上のピクセル位置を受け取り、その位置を通るワールド空間のレイを返します
	 *
	 * @param invViewProj     クリップからワールドへの行列
	 * @param cameraPos       カメラのワールド位置
	 * @param cameraForward   カメラの視線方向
	 * @param orthographic    正射影の場合は true
	 * @param px              ピクセル位置の x。左上が原点です
	 * @param py              ピクセル位置の y。左上が原点です
	 * @param viewportWidth   ビューポートの幅。0 以下の場合は 1 として扱います
	 * @param viewportHeight  ビューポートの高さ。0 以下の場合は 1 として扱います
	 */
	inline ViewRay ViewRayFromViewport(const Matrix44f& invViewProj, const Vector3f& cameraPos,
		const Vector3f& cameraForward, const bool orthographic, const float px, const float py,
		const float viewportWidth, const float viewportHeight)
	{
		return ViewRayFromUv(invViewProj, cameraPos, cameraForward, orthographic,
			px / (viewportWidth > 0.0f ? viewportWidth : 1.0f), py / (viewportHeight > 0.0f ? viewportHeight : 1.0f));
	}

	class PostProcessSnapshot; // 定義は ZnRenderer/PostProcess/PostProcessSnapshot.h。RenderCore はポインタで指すだけ
	struct GizmoDrawState;     // 定義は ZnRenderCore/TransformGizmo.h。ここではポインタで指すだけ

	/** RenderView の名前と、描画先の矩形の指定です */
	struct RenderViewDesc final
	{
		StringId name{};
		rhi::Viewport viewport{};
		rhi::ScissorRect scissor{};
		bool useViewport{ false };
		bool useScissor{ false };
	};

	/**
	 * 1 つのビューを 1 フレーム描くための情報です。カメラの変換と寸法、そのビューに描くタグ別の draw list を持ちます
	 *
	 * パイプラインが SetDrawListMask で、このフレームに必要なリストを宣言します。feature は NeedsDrawList が
	 * true を返すリストにだけ DrawPacket を追加し、パスは自分のタグのリストを読みます
	 */
	class ZNRENDERCORE_API RenderView final
	{
	public:
		RenderView();
		~RenderView();

		explicit RenderView(RenderViewDesc desc);

		RenderView(const RenderView&) = delete;
		RenderView& operator=(const RenderView&) = delete;
		RenderView(RenderView&&) noexcept;
		RenderView& operator=(RenderView&&) noexcept;

		/** 名前と、描画先の矩形の指定を取得します */
		const RenderViewDesc& GetDesc() const;

		/** 名前と、描画先の矩形の指定を設定します */
		void SetDesc(RenderViewDesc desc);

		/** ビューの名前を取得します */
		StringId GetName() const;

		/** ビューの名前を設定します */
		void SetName(StringId name);

		//--- 寸法 ---

		/**
		 * 内部解像度を設定します。シーンを描く寸法で、G-Buffer、ライティング、TAA などの全部のパスがこの寸法で確保します。
		 * 出力解像度と違う場合は、出力の段でアップスケールされます
		 */
		void SetDimensions(uint32_t width, uint32_t height) { _width = width; _height = height; }

		/** 内部解像度の幅を取得します */
		uint32_t GetWidth() const { return _width; }

		/** 内部解像度の高さを取得します */
		uint32_t GetHeight() const { return _height; }

		/**
		 * 出力解像度を設定します。最終画像の寸法で、エディタのオーバーレイとピッキングの座標もこの寸法です。
		 * 結線層が viewport の大きさを設定します。0 を設定すると、内部解像度と同じ扱いになります
		 */
		void SetOutputDimensions(uint32_t width, uint32_t height) { _outputWidth = width; _outputHeight = height; }

		/** 出力解像度の幅を取得します。未設定の場合は内部解像度の幅を返します */
		uint32_t GetOutputWidth() const { return _outputWidth != 0 ? _outputWidth : _width; }

		/** 出力解像度の高さを取得します。未設定の場合は内部解像度の高さを返します */
		uint32_t GetOutputHeight() const { return _outputHeight != 0 ? _outputHeight : _height; }

		/** 出力解像度に対する内部解像度の比を取得します。1 は等倍です */
		float GetRenderScale() const
		{
			return GetOutputWidth() > 0 ? static_cast<float>(_width) / static_cast<float>(GetOutputWidth()) : 1.0f;
		}

		/** 内部解像度と出力解像度が違うかどうかを返します */
		bool IsUpscaled() const { return GetOutputWidth() != _width || GetOutputHeight() != _height; }

		//--- カメラの変換 ---

		/** カメラの near 平面までの距離を設定します。Clustered の froxel を Z 方向に分ける時に使います */
		void SetNearPlane(float nearPlane) { _nearPlane = nearPlane; }

		/** カメラの near 平面までの距離を取得します */
		float GetNearPlane() const { return _nearPlane; }

		/**
		 * ワールドからビューへの行列と、ビューからクリップへの行列を設定します。
		 * GetViewProj と GetUnjitteredViewProj も、この 2 つを合成した値に更新されます
		 */
		void SetViewTransforms(const Matrix44f& worldToView, const Matrix44f& viewToClip)
		{
			_worldToView = worldToView;
			_viewToClip = viewToClip;
			_worldToClip = viewToClip * worldToView;
			_unjitteredWorldToClip = _worldToClip; // ジッタを注入する側が、後から上書きする
		}

		/** ワールドからビューへの行列を取得します */
		const Matrix44f& GetWorldToView() const { return _worldToView; }

		/** ビューからクリップへの行列を取得します */
		const Matrix44f& GetViewToClip() const { return _viewToClip; }

		/**
		 * カメラの位置、右方向、上方向をワールド空間で取得します。
		 * WorldToView が回転と平行移動だけの行列であることを前提にします
		 */
		Vector3f GetCameraPosition() const { return CameraPositionFromWorldToView(_worldToView); }
		Vector3f GetCameraRight() const { return CameraRightFromWorldToView(_worldToView); }
		Vector3f GetCameraUp() const { return CameraUpFromWorldToView(_worldToView); }

		/** カメラの視線方向をワールド空間で取得します。正規化済みで、ビューの -Z 軸です */
		Vector3f GetCameraForward() const { return CameraForwardFromWorldToView(_worldToView); }

		/** 正射影のビューかどうかを返します */
		bool IsOrthographic() const { return IsOrthographicProjection(_viewToClip); }

		/**
		 * 射影の y 方向の拡大率を取得します。透視では cot(fovY/2)、正射影では 1/halfHeight です。
		 * 画面上の大きさを一定に保つ換算と、FOV の変化の検出に使います
		 */
		float GetProjectionScaleY() const { return zen::ProjectionScaleY(_viewToClip); }

		/** ワールドからクリップへの合成行列を取得します。GPU へ渡すビュー定数の viewProj と同じ値です */
		const Matrix44f& GetViewProj() const { return _worldToClip; }

		//--- テンポラル再投影とジッタ ---

		/**
		 * 前フレームの、ジッタ無しのワールドからクリップへの行列を設定します。GPU のオクルージョンカリングが、
		 * 前フレームの Hi-Z を引く時の再投影に使います。初回とカメラカットでは、現在の値と同じ行列を設定します
		 */
		void SetPrevViewProj(const Matrix44f& prevViewProj) { _prevWorldToClip = prevViewProj; }

		/** 前フレームの、ジッタ無しのワールドからクリップへの行列を取得します */
		const Matrix44f& GetPrevViewProj() const { return _prevWorldToClip; }

		/**
		 * 現フレームの、ジッタ無しのワールドからクリップへの行列を設定します。TAA のジッタを注入する側が、
		 * 注入する前の値で上書きします。テンポラル再投影では、GetPrevViewProj とこの行列の逆行列を組で使ってください。
		 * ジッタ入りの逆行列と混ぜると、再投影の誤差がフレームごとに振動します
		 */
		void SetUnjitteredViewProj(const Matrix44f& viewProj) { _unjitteredWorldToClip = viewProj; }

		/** 現フレームの、ジッタ無しのワールドからクリップへの行列を取得します */
		const Matrix44f& GetUnjitteredViewProj() const { return _unjitteredWorldToClip; }

		/**
		 * TAA のジッタを NDC の単位で設定します。注入する側が viewToClip から引いた値の控えです。
		 * GPU カリングなどが、ジッタ無しの行列を復元するために使います
		 */
		void SetJitter(float x, float y) { _jitterX = x; _jitterY = y; }

		/** TAA のジッタを NDC の単位で取得します。既定は 0 です */
		float GetJitterX() const { return _jitterX; }
		float GetJitterY() const { return _jitterY; }

		/**
		 * このフレームでテンポラル蓄積が実際に走るかどうかを設定します。TAA と外部アップスケーラが対象です。
		 * 外部アップスケーラの初期化に失敗すると、AA モードの設定値はそのままで、ジッタも蓄積も無くなります。
		 * 設定値からはこの状態が分からないので、ジッタを注入する側が結果を設定します
		 */
		void SetTemporalAccumulationActive(bool active) { _temporalAccumulationActive = active; }

		/** このフレームでテンポラル蓄積が走るかどうかを返します。時間で位相を回すパスが読みます。既定は false です */
		bool IsTemporalAccumulationActive() const { return _temporalAccumulationActive; }

		//--- ビュー定数 ---

		/** GPU へ送ったビュー定数のアドレスを設定します。ビューを準備する側が毎フレーム設定し、feature は読むだけです */
		void SetViewConstants(rhi::GpuVirtualAddress va) { _viewConstants = va; }

		/** ビュー定数のアドレスを取得します */
		rhi::GpuVirtualAddress GetViewConstants() const { return _viewConstants; }

		/**
		 * ジッタ無しのビュー定数のアドレスを設定します。viewProj と invViewProj がジッタ無しで、ほかは GetViewConstants と同じ値です。
		 * TAA の後に重ねるオーバーレイは、テンポラル蓄積を受けないので、こちらで描いてください。
		 * ジッタ入りの行列で描くと、フレームごとに半ピクセルほど揺れて見えます
		 */
		void SetViewConstantsUnjittered(rhi::GpuVirtualAddress va) { _viewConstantsUnjittered = va; }

		/** ジッタ無しのビュー定数のアドレスを取得します。未設定の場合は GetViewConstants と同じ値を返します */
		rhi::GpuVirtualAddress GetViewConstantsUnjittered() const
		{
			return _viewConstantsUnjittered != 0 ? _viewConstantsUnjittered : _viewConstants;
		}

		//--- メッシュレットの経路 ---

		/**
		 * メッシュレットの VisBuffer 経路がこのビューで有効かどうかを設定します。true の場合、MeshFeature は
		 * メッシュレットに対応したインスタンスを GBuffer のリストへ追加しません。GPU 駆動の経路が描くためです。
		 * ShadowDepth、Velocity、Picking、SelectionMask のリストは変わりません。
		 * プローブの面のように VisBuffer を持たないビューでは、false のままにします
		 */
		void SetMeshletGBufferSkip(bool skip) { _meshletGBufferSkip = skip; }

		/** メッシュレットに対応したインスタンスを GBuffer のリストから外すかどうかを返します */
		bool IsMeshletGBufferSkipped() const { return _meshletGBufferSkip; }

		/**
		 * メッシュレットシャドウがこのビューで有効かどうかを設定します。true の場合、MeshFeature は
		 * メッシュレットに対応したインスタンスを ShadowDepth のリストへ追加しません。
		 * 対応の判定は GBuffer の側と同じものを使うので、二重に描くことも欠けることもありません
		 */
		void SetMeshletShadowSkip(bool skip) { _meshletShadowSkip = skip; }

		/** メッシュレットに対応したインスタンスを ShadowDepth のリストから外すかどうかを返します */
		bool IsMeshletShadowSkipped() const { return _meshletShadowSkip; }

		//--- ビューの同一性と時刻 ---

		/**
		 * ビューを見分ける ID を設定します。履歴テクスチャのような視点ごとのリソースを、パスがビューごとに引くためのキーです。
		 * 0 は無効を表します。RenderCore を Engine の層に依存させないために、整数で持ちます
		 */
		void SetViewId(uint64_t viewId) { _viewId = viewId; }

		/** ビューを見分ける ID を取得します */
		uint64_t GetViewId() const { return _viewId; }

		/** Engine のフレーム番号を設定します。単調に増える値で、履歴テクスチャの切り替えとノイズの番号に使います */
		void SetFrameIndex(uint64_t frameIndex) { _frameIndex = frameIndex; }

		/** Engine のフレーム番号を取得します */
		uint64_t GetFrameIndex() const { return _frameIndex; }

		/** テンポラル履歴の世代を設定します。カメラカットなどで進む値です */
		void SetTemporalEpoch(uint32_t epoch) { _temporalEpoch = epoch; }

		/** テンポラル履歴の世代を取得します */
		uint32_t GetTemporalEpoch() const { return _temporalEpoch; }

		/** 履歴テクスチャと露出適応へ渡すキーを取得します。フレーム番号と世代の組です */
		TemporalHistoryKey GetHistoryKey() const { return TemporalHistoryKey{ .frameIndex = _frameIndex, .epoch = _temporalEpoch }; }

		/** Engine の経過時間を秒で設定します。マテリアルの Time ノードが使います */
		void SetTimeSeconds(double timeSeconds) { _timeSeconds = timeSeconds; }

		/** Engine の経過時間を、float に丸めた秒で取得します */
		float GetTimeSeconds() const { return static_cast<float>(_timeSeconds); }

		/** Engine の経過時間を、double のままの秒で取得します */
		double GetTimeSecondsPrecise() const { return _timeSeconds; }

		//--- 結線層が毎フレーム設定するもの ---

		/**
		 * ビュー単位の描画設定を設定します。持ち主は Engine の ViewportContext で、結線層が毎フレーム写します。
		 * 描画中に読む値は CVar ではなく、これです
		 */
		void SetSettings(const RenderViewSettings& settings) { _settings = settings; }

		/** ビュー単位の描画設定を取得します */
		const RenderViewSettings& GetSettings() const { return _settings; }

		/** このビューの解決済みのポストプロセスを設定します。結線層が同期点で組んだものを指します */
		void SetPostProcess(const PostProcessSnapshot* snapshot) { _postProcess = snapshot; }

		/** ポストプロセスを取得します。未設定の場合は null を返し、読む側は登録された既定値を使います */
		const PostProcessSnapshot* GetPostProcessOrNull() const { return _postProcess; }

		/**
		 * このビューを表示する先を設定します。SDR か HDR か、ピークの輝度、紙白の輝度を持ちます。
		 * 持ち主は表示の側で、結線層が毎フレーム設定します
		 *
		 * @see Docs/Design/HdrOutput.md
		 */
		void SetDisplayOutput(const DisplayOutput& output) { _displayOutput = output; }

		/** このビューを表示する先を取得します。既定は SDR です */
		const DisplayOutput& GetDisplayOutput() const { return _displayOutput; }

		/**
		 * このビューに描くデバッグ線を設定します。同期点で公開された線分で、持ち主はフレームパケットです。
		 * DebugDrawPass はこれだけを読み、シーンのキューを描画中に読みません
		 */
		void SetDebugLines(const Span<const DebugLineSegment> lines) { _debugLines = lines; }

		/** このビューに描くデバッグ線を取得します。既定は空です */
		Span<const DebugLineSegment> GetDebugLines() const { return _debugLines; }

		/**
		 * このフレームのギズモの見た目を設定します。同期点で公開された値で、持ち主はフレームパケットです。
		 * GizmoPass はこれだけを読み、グローバルの TransformGizmo を描画中に読みません
		 */
		void SetGizmoDrawState(const GizmoDrawState* const state) { _gizmoDrawState = state; }

		/** ギズモの見た目を取得します。null の場合はギズモを描きません */
		const GizmoDrawState* GetGizmoDrawStateOrNull() const { return _gizmoDrawState; }

		/**
		 * このビューと同じ scene を描くほかのビューが、パストレーサを使うかどうかを設定します。
		 * scene の準備はフレームに 1 回で、最初に描いたビューから決まります。
		 * そのため、結線層が全部のビューの設定から求めて設定します
		 */
		void SetScenePathTracerDemand(const bool demand) { _scenePathTracerDemand = demand; }

		/** 同じ scene を描くほかのビューが、パストレーサを使うかどうかを返します */
		bool HasScenePathTracerDemand() const { return _scenePathTracerDemand; }

		//--- 描画先の矩形 ---

		/** 描画先のビューポートを設定します。ExecuteDrawList が、リストを発行する前に適用します */
		void SetViewport(const rhi::Viewport& viewport);

		/** ビューポートの指定を外します */
		void ClearViewport();

		/** 描画先のシザー矩形を設定します。ExecuteDrawList が、リストを発行する前に適用します */
		void SetScissor(const rhi::ScissorRect& scissor);

		/** シザー矩形の指定を外します */
		void ClearScissor();

		//--- draw list ---

		/** このフレームに集めるリストを設定します。既定は GBuffer だけです */
		void SetDrawListMask(DrawListMask mask) { _collectMask = mask; }

		/** このフレームに集めるリストを取得します */
		DrawListMask GetDrawListMask() const { return _collectMask; }

		/** 指定されたタグのリストを集めるかどうかを返します。feature は、true のリストにだけ DrawPacket を追加します */
		bool NeedsDrawList(DrawListTag tag) const { return _collectMask.Has(tag); }

		/**
		 * 指定されたタグのリストにある DrawPacket の数を取得します
		 *
		 * @pre tag.IsValid()
		 */
		size_t NumDrawPackets(DrawListTag tag) const;

		/**
		 * 指定されたタグのリストに DrawPacket があるかどうかを返します
		 *
		 * @pre tag.IsValid()
		 */
		bool HasDrawPackets(DrawListTag tag) const;

		/**
		 * 指定されたタグのリストに、count 個ぶんの領域を確保します
		 *
		 * @pre tag.IsValid()
		 */
		void ReserveDrawPackets(DrawListTag tag, size_t count);

		/** 全部のリストを空にします。名前、矩形の指定、変換は残ります */
		void ResetDrawPackets();

		/**
		 * 指定されたタグのリストに DrawPacket を追加します
		 *
		 * @pre tag.IsValid()
		 */
		void AddDrawPacket(DrawListTag tag, const DrawPacket& packet);

		/**
		 * 指定されたタグのリストに DrawPacket をムーブして追加します
		 *
		 * @pre tag.IsValid()
		 */
		void AddDrawPacket(DrawListTag tag, DrawPacket&& packet);

		/**
		 * 指定されたタグのリストを取得します
		 *
		 * @pre tag.IsValid()
		 */
		zen::Span<const DrawPacket> GetDrawList(DrawListTag tag) const;

		/**
		 * 指定されたタグのリストを、sortKey の昇順に並べ替えます
		 *
		 * @pre tag.IsValid()
		 */
		void SortDrawList(DrawListTag tag);

		/**
		 * ビューポートとシザー矩形の指定があれば適用し、指定されたタグのリストを順に発行します
		 *
		 * @pre tag.IsValid()
		 */
		void ExecuteDrawList(DrawListTag tag, rhi::CommandContext& commandContext) const;

	private:
		RenderViewDesc _desc{};

		// 寸法
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		uint32_t _outputWidth{ 0 };
		uint32_t _outputHeight{ 0 };

		// カメラの変換
		float _nearPlane{ 0.1f };
		Matrix44f _worldToView{ Matrix44f::Identity };
		Matrix44f _viewToClip{ Matrix44f::Identity };
		Matrix44f _worldToClip{ Matrix44f::Identity };

		// テンポラル再投影とジッタ
		Matrix44f _prevWorldToClip{ Matrix44f::Identity };
		Matrix44f _unjitteredWorldToClip{ Matrix44f::Identity };
		float _jitterX{ 0.0f };
		float _jitterY{ 0.0f };
		bool _temporalAccumulationActive{ false };

		// ビュー定数
		rhi::GpuVirtualAddress _viewConstants{ 0 };
		rhi::GpuVirtualAddress _viewConstantsUnjittered{ 0 };

		// メッシュレットの経路
		bool _meshletGBufferSkip{ false };
		bool _meshletShadowSkip{ false };

		// ビューの同一性と時刻
		uint64_t _viewId{ 0 };
		uint64_t _frameIndex{ 0 };
		uint32_t _temporalEpoch{ 0 };
		double _timeSeconds{ 0.0 };

		// 結線層が毎フレーム設定するもの
		RenderViewSettings _settings{};
		const PostProcessSnapshot* _postProcess{ nullptr };
		DisplayOutput _displayOutput{};
		Span<const DebugLineSegment> _debugLines{};
		const GizmoDrawState* _gizmoDrawState{ nullptr };
		bool _scenePathTracerDemand{ false };

		// draw list。リストはタグの登録数の上限ぶんを常に持つので、ビューを作る順序を問わない。
		DrawListMask _collectMask{ DrawListMask::Bit(DrawListTags::GBuffer) };
		TArray<DrawPacket> _drawLists[kDrawListTagCapacity]{};
	};
}
