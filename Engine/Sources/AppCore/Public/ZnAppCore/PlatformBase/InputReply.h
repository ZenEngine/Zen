#pragma once

namespace zen
{
	/**
	* 入力イベントの処理結果。`bool` 直返しより意図が明確。
	* `InputReply::Handled()` を返すと InputRouter は下流への配信を止める(消費)。
	* 未処理は `InputReply::Unhandled()`。判定は `IsHandled()`。
	*/
	class InputReply final
	{
	public:
		[[nodiscard]] static InputReply Handled() { return InputReply{ true }; }
		[[nodiscard]] static InputReply Unhandled() { return InputReply{ false }; }

		[[nodiscard]] bool IsHandled() const { return _handled; }

	private:
		explicit InputReply(bool handled) : _handled{ handled } {}
		bool _handled{ false };
	};
}
