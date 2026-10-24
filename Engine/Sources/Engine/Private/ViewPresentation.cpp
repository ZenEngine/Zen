#include <ZnEngine/ViewPresentation.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		IViewPresentation* g_viewPresentation{ nullptr };
	}

	void SetViewPresentation(IViewPresentation* const presentation) noexcept
	{
		g_viewPresentation = presentation;
	}

	IViewPresentation* GetViewPresentation() noexcept
	{
		return g_viewPresentation;
	}

	void ScreenFade::FadeOut(const float seconds)
	{
		_waitRequestPending = false;
		_fadeOutSeconds = (std::max)(seconds, 0.0f);
		_phase = _fadeOutSeconds > 0.0f ? Phase::FadingOut : Phase::Black;
		if (_phase == Phase::Black)
		{
			_alpha = 1.0f;
		}
	}

	void ScreenFade::FadeIn(const float seconds, const bool waitForTextures, const float maxWaitSeconds)
	{
		_fadeInSeconds = (std::max)(seconds, 0.0f);
		if (waitForTextures)
		{
			_phase = Phase::WaitingForTextures;
			_waitedSeconds = 0.0f;
			_maxWaitSeconds = (std::max)(maxWaitSeconds, 0.0f);
			_waitRequestPending = true;
			return;
		}
		_waitRequestPending = false;
		_phase = Phase::FadingIn;
	}

	void ScreenFade::CancelTextureWait()
	{
		if (_phase == Phase::WaitingForTextures)
		{
			_waitRequestPending = false;
			_phase = Phase::FadingIn;
		}
	}

	bool ScreenFade::TakeTextureWaitRequest() noexcept
	{
		const bool pending{ _waitRequestPending };
		_waitRequestPending = false;
		return pending;
	}

	void ScreenFade::Advance(const float deltaSeconds, const bool texturesSettled)
	{
		const float dt{ (std::max)(deltaSeconds, 0.0f) };
		switch (_phase)
		{
		case Phase::Clear:
		case Phase::Black:
			return;
		case Phase::FadingOut:
			_alpha = _fadeOutSeconds > 0.0f ? (std::min)(1.0f, _alpha + dt / _fadeOutSeconds) : 1.0f;
			if (_alpha >= 1.0f)
			{
				_phase = Phase::Black;
			}
			return;
		case Phase::WaitingForTextures:
			// 待ち続けない: ゲートの終端(揃った / 失敗 / 時間切れ / 打ち切り)か、上限の秒数で戻し始める。
			_waitedSeconds += dt;
			if (texturesSettled || _waitedSeconds >= _maxWaitSeconds)
			{
				_waitRequestPending = false;
				_phase = Phase::FadingIn;
			}
			return;
		case Phase::FadingIn:
			_alpha = _fadeInSeconds > 0.0f ? (std::max)(0.0f, _alpha - dt / _fadeInSeconds) : 0.0f;
			if (_alpha <= 0.0f)
			{
				_phase = Phase::Clear;
			}
			return;
		}
	}
}
