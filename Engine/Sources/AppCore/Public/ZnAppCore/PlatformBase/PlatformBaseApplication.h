#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <memory>

namespace zen
{
	class PlatformBaseWindow;
	struct WindowCreateInfo;

	enum class MessageBoxButtons : uint8_t { Ok, OkCancel, YesNo, YesNoCancel };
	enum class MessageBoxIcon : uint8_t { None, Information, Warning, Error, Question };
	enum class MessageBoxResult : uint8_t { Ok, Cancel, Yes, No };

	/** ファイルダイアログのフィルタ(例: name=u8"画像", pattern=u8"*.png;*.jpg")。 */
	struct FileDialogFilter final
	{
		StringView name{};
		StringView pattern{};
	};

	struct FileDialogOptions final
	{
		StringView title{};
		Span<const FileDialogFilter> filters{};
		StringView defaultPath{};		// 初期フォルダ(空=OS 既定)
		StringView defaultFileName{};	// 保存時の初期ファイル名
		bool multiSelect{ false };		// 開くのみ
		PlatformBaseWindow* owner{ nullptr };
	};

	class ZNAPPCORE_API PlatformBaseApplication
	{
	public:
		virtual ~PlatformBaseApplication() = default;

		virtual std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) = 0;

		/** OS縺ｮ繝｡繝・そ繝ｼ繧ｸ繧ｭ繝･繝ｼ繧貞・逅・☆繧九よｯ弱ヵ繝ｬ繝ｼ繝蜻ｼ縺ｶ縺薙→縲・*/
		virtual void PumpMessages() = 0;

		/** 繧ｦ繧｣繝ｳ繝峨え繧ｯ繝ｭ繝ｼ繧ｺ遲峨↓繧医ｊ繧｢繝励Μ繧ｱ繝ｼ繧ｷ繝ｧ繝ｳ縺ｮ邨ゆｺ・′隕∵ｱゅ＆繧後※縺・ｋ縺九・*/
		[[nodiscard]] bool IsExitRequested() const noexcept { return _exitRequested; }

		//--- 繧ｯ繝ｪ繝・・繝懊・繝・繝・く繧ｹ繝医・縺ｿ縲よ里螳壹・髱槫ｯｾ蠢・

		[[nodiscard]] virtual bool GetClipboardText(String& /*out*/) { return false; }
		virtual bool SetClipboardText(StringView /*text*/) { return false; }

		//--- ネイティブダイアログ(同期・モーダル。呼び出し中はメッセージループが OS 側で回る)

		/** メッセージボックス。既定実装は Ok を返す(ヘッドレス/非対応プラットフォーム)。 */
		virtual MessageBoxResult ShowMessageBox(PlatformBaseWindow* /*owner*/, StringView /*title*/, StringView /*text*/,
			MessageBoxButtons /*buttons*/ = MessageBoxButtons::Ok, MessageBoxIcon /*icon*/ = MessageBoxIcon::None)
		{
			return MessageBoxResult::Ok;
		}
		/** ファイルを開く。true=選択した(outPaths に UTF-8 パス。multiSelect でなければ 1 つ)。 */
		virtual bool ShowOpenFileDialog(const FileDialogOptions& /*options*/, TArray<String>& /*outPaths*/) { return false; }
		/** 名前を付けて保存。 */
		virtual bool ShowSaveFileDialog(const FileDialogOptions& /*options*/, String& /*outPath*/) { return false; }
		/** フォルダ選択。 */
		virtual bool ShowFolderDialog(const FileDialogOptions& /*options*/, String& /*outPath*/) { return false; }

	protected:
		bool _exitRequested{ false };
	};
}
