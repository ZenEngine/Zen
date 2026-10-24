#pragma once
#include <ZnEngine/EngineApi.h>
#include <cstdint>

namespace zen
{
	struct CameraState;

	/**
	* 画面のフェード(暗転 / 暗転明け)。viewport ごとに 1 個(フレーム駆動側が持ち、毎フレーム Advance して
	* RenderViewSettings::screenFade へ写す)。Docs/Design/VideoMemoryBudget.md §8.2 段階 5。
	*  - FadeOut: 黒へ寄せる(秒数 0 = 即座に黒)。
	*  - FadeIn: 黒から戻す。waitForTextures = 暗転明けの見え方のテクスチャが揃うまで黒を保つ(フレーム駆動側が
	*    TakeTextureWaitRequest を見て先読みを出し、そのゲートが終端になったら Advance に settled を渡す)。
	*    **待ち続けない**: ゲートが失敗・時間切れ・打ち切りでも終端 = settled。さらに maxWaitSeconds を過ぎたら
	*    ゲートを待たずに戻し始める(先読みが出せなかった場合も含む)。
	*  - ロード画面・暗転は**必須ではない**(呼ばなければ何もしない)。
	*/
	class ZNENGINE_API ScreenFade final
	{
	public:
		enum class Phase : uint8_t
		{
			Clear,
			FadingOut,
			Black,
			WaitingForTextures,
			FadingIn,
		};

		void FadeOut(float seconds);
		void FadeIn(float seconds, bool waitForTextures, float maxWaitSeconds);
		/** 待ちを打ち切って戻し始める(待っていなければ何もしない)。 */
		void CancelTextureWait();
		/** 1 フレーム進める。texturesSettled = 先読みのゲートが終端(揃った / 失敗 / 時間切れ / 打ち切り)。 */
		void Advance(float deltaSeconds, bool texturesSettled);
		/** テクスチャの待ちが始まった(先読みを出すべき)ことを 1 回だけ返す。 */
		[[nodiscard]] bool TakeTextureWaitRequest() noexcept;

		[[nodiscard]] float Alpha() const noexcept { return _alpha; }
		[[nodiscard]] Phase GetPhase() const noexcept { return _phase; }

	private:
		Phase _phase{ Phase::Clear };
		float _alpha{ 0.0f };
		float _fadeInSeconds{ 0.0f };
		float _fadeOutSeconds{ 0.0f };
		float _waitedSeconds{ 0.0f };
		float _maxWaitSeconds{ 0.0f };
		bool _waitRequestPending{ false };
	};

	/** 見え方の先読みの状態(RenderSystem::ViewPrefetchState と同じ並び)。 */
	enum class ViewPrefetchStatus : uint8_t
	{
		Unknown,
		Waiting,
		Ready,
		Degraded,
		TimedOut,
		Cancelled,
	};

	/**
	* スクリプト(ScriptHost)から見える「見せ方」の口: 画面フェードと、カメラの見え方の先読み(次のショットへ切り替える前に
	* テクスチャを揃える)。実装はフレーム駆動側(EngineLoop。描画システムを知っている)。未設定 = 機能なし。
	*/
	class IViewPresentation
	{
	public:
		virtual ~IViewPresentation() = default;
		/** view(0 = メイン)の画面フェード(無ければ null)。 */
		[[nodiscard]] virtual ScreenFade* GetScreenFade(int32_t view) = 0;
		/**
		* camera の見え方のテクスチャを先読みしてチケットを返す(0 = 出せなかった)。maxWaitSeconds で必ず終端になる。
		* 終端で要求は返る(打ち切りは CancelPrefetch)。
		*/
		[[nodiscard]] virtual uint32_t PrefetchCamera(int32_t view, const CameraState& camera, float maxWaitSeconds) = 0;
		[[nodiscard]] virtual ViewPrefetchStatus GetPrefetchStatus(uint32_t ticket) const = 0;
		virtual void CancelPrefetch(uint32_t ticket) = 0;
	};

	ZNENGINE_API void SetViewPresentation(IViewPresentation* presentation) noexcept;
	[[nodiscard]] ZNENGINE_API IViewPresentation* GetViewPresentation() noexcept;
}
