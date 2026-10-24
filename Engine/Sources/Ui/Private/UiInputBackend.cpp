#include "UiInputBackend.h"
#include <ZnUiCore/Input/UiEvents.h>

#include <ZnUi/UiSystem.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnCore/Containers/TempArray.h>

namespace zen
{
	UiInputBackend::Target UiInputBackend::Resolve(PlatformBaseWindow& window) noexcept
	{
		Target target{};
		if (_uiSystem->IsMainWindow(window))
		{
			target.root = &_uiSystem->GetRoot();
			target.scale = _uiSystem->GetContentScale();
			target.lastMouse = &_lastMousePosition;
			target.main = true;
			return target;
		}
		if (UiWindowSurface* const surface{ _uiSystem->FindSurface(window) }; surface != nullptr && surface->open)
		{
			target.root = surface->root.get();
			target.scale = surface->contentScale;
			target.lastMouse = &surface->lastMousePosition;
		}
		return target;
	}

	void UiInputBackend::OnWindowResized(PlatformBaseWindow& /*window*/, uint32_t /*newWidth*/, uint32_t /*newHeight*/)
	{
	}

	InputReply UiInputBackend::OnMouseMove(PlatformBaseWindow& window, const float x, const float y)
	{
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return InputReply::Unhandled();
		}
		// OSからは物理px。UIツリーは論理px(DPIスケール除算)で扱う。
		*target.lastMouse = Vector2f{ x, y } * (1.0f / target.scale);
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = ui::UiPointerEventType::Move, .position = *target.lastMouse }) };
		const CursorShape cursor{ dispatcher.QueryCursorShape(*target.lastMouse) };
		if (target.main)
		{
			_desiredCursor = cursor;	// メイン窓は UiRenderer が ImGui と合成して適用する
		}
		else
		{
			window.SetCursorShape(cursor);	// 追加窓は ImGui が無いので直接
		}
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnMouseButton(PlatformBaseWindow& window, const MouseButton button, const bool pressed,
		const KeyModifier modifiers)
	{
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = pressed ? ui::UiPointerEventType::Down : ui::UiPointerEventType::Up,
			.position = *target.lastMouse,
			.button = button,
			.modifiers = modifiers }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnMouseWheel(PlatformBaseWindow& window, const float deltaX, const float deltaY)
	{
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		const bool consumed{ dispatcher.QueuePointerEvent(ui::UiPointerEvent{
			.type = ui::UiPointerEventType::Wheel,
			.position = *target.lastMouse,
			.wheelDelta = Vector2f{ deltaX, deltaY } }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnKeyEvent(PlatformBaseWindow& window, const Key key, const bool pressed, const KeyModifier modifiers)
	{
		// 消費判定(フォーカス中のナビキー / テキスト入力中の全キー / モーダル中の Escape)は
		// dispatcher が同期で返す。未消費キーは積まれず、ゲーム側のバインドへ流れる。
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		const bool consumed{ dispatcher.QueueKeyEvent(ui::UiKeyEvent{ .key = key, .modifiers = modifiers, .pressed = pressed }) };
		return consumed ? InputReply::Handled() : InputReply::Unhandled();
	}

	bool UiInputBackend::OnCloseRequested(PlatformBaseWindow& window)
	{
		// 追加窓(UiSystem のサーフェス)の × は UiSystem が閉じる。メイン窓は従来どおり(アプリ終了)。
		if (UiWindowSurface* const surface{ _uiSystem->FindSurface(window) }; surface != nullptr && surface->open)
		{
			_uiSystem->CloseWindow(*surface);
			return true;
		}
		return false;
	}

	bool UiInputBackend::OnFileDrag(PlatformBaseWindow& window, const FileDragEvent& event)
	{
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return false;
		}
		TempArray<StringView> paths;
		for (std::size_t i{ 0 }; i < event.pathCount; ++i)
		{
			paths.Add(StringView{ event.paths[i] });
		}
		ui::UiFileDragEvent uiEvent{};
		switch (event.kind)
		{
		case FileDragKind::Enter: uiEvent.kind = ui::UiFileDragKind::Enter; break;
		case FileDragKind::Over: uiEvent.kind = ui::UiFileDragKind::Over; break;
		case FileDragKind::Leave: uiEvent.kind = ui::UiFileDragKind::Leave; break;
		case FileDragKind::Drop: uiEvent.kind = ui::UiFileDragKind::Drop; break;
		}
		uiEvent.position = Vector2f{ event.x, event.y } * (1.0f / target.scale);
		uiEvent.paths = Span<const StringView>{ paths.GetData(), paths.Num() };
		return target.root->GetInputDispatcher().DispatchFileDrag(uiEvent);
	}

	InputReply UiInputBackend::OnChar(PlatformBaseWindow& window, const uint32_t codepoint)
	{
		// 制御文字(Enter/Tab/Backspace/Escape の WM_CHAR)は文字入力ではない(キーイベント側で扱う)。
		const Target target{ Resolve(window) };
		if (target.root == nullptr || codepoint < 0x20u || codepoint == 0x7Fu)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		return dispatcher.QueueTextInput(codepoint) ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply UiInputBackend::OnImeComposition(PlatformBaseWindow& window, const ImeCompositionEvent& event)
	{
		const Target target{ Resolve(window) };
		if (target.root == nullptr)
		{
			return InputReply::Unhandled();
		}
		ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
		if (!dispatcher.WantsTextInput())
		{
			return InputReply::Unhandled();	// OS 既定(合成窓表示・確定は OnChar)
		}
		const StringView text{ event.text != nullptr ? StringView{ event.text, event.length } : StringView{} };
		switch (event.kind)
		{
		case ImeCompositionKind::Start:
			return InputReply::Handled();	// 合成を所有する(未確定文字列は TextBox が描く)
		case ImeCompositionKind::Update:
			dispatcher.QueueImeComposition(text, event.caret, /*isResult*/ false);
			return InputReply::Handled();
		case ImeCompositionKind::Result:
			dispatcher.QueueImeComposition(text, 0, /*isResult*/ true);
			return InputReply::Handled();
		case ImeCompositionKind::End:
			dispatcher.QueueImeComposition(StringView{}, 0, /*isResult*/ false);
			return InputReply::Handled();
		}
		return InputReply::Unhandled();
	}

	void UiInputBackend::OnFocusChanged(PlatformBaseWindow& window, const bool focused)
	{
		// 窓のフォーカス喪失: 押下追跡を打ち切る(Up が来ない)。UI のフォーカスは保持する。
		const Target target{ Resolve(window) };
		if (!focused && target.root != nullptr)
		{
			ui::UiInputDispatcher& dispatcher{ target.root->GetInputDispatcher() };
			if (ui::UiWidget* const capture{ dispatcher.GetPointerCapture() })
			{
				dispatcher.ReleasePointerCapture(*capture);
			}
		}
	}
}
