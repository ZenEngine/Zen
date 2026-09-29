// ネイティブダイアログ(MessageBox / IFileDialog)。同期・モーダル。
// 無人実行(IsUnattended)では窓を出さず、ログに残して「キャンセル側」の結果を返す(待ち続けて止まらないため)。
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Unattended.h>

#include <shobjidl.h>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogDialogs, Info, All);

		/** 無人実行ならダイアログを出さずにログだけ残して true を返す。 */
		[[nodiscard]] bool SkipDialogWhenUnattended(const char* const kind, const StringView title)
		{
			if (!IsUnattended())
			{
				return false;
			}
			ZEN_LOG(LogDialogs, Warning, u8"Unattended: skipped {Kind} '{Title}'", kind, title);
			return true;
		}

		[[nodiscard]] HWND OwnerHwnd(PlatformBaseWindow* const owner) noexcept
		{
			return owner != nullptr ? static_cast<HWND>(owner->GetWindowHandle()) : nullptr;
		}

		[[nodiscard]] std::wstring ToWide(const StringView text)
		{
			if (text.IsEmpty())
			{
				return std::wstring{};
			}
			const int needed{ ::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text.GetData()),
				static_cast<int>(text.Len()), nullptr, 0) };
			std::wstring wide(static_cast<std::size_t>(needed), L'\0');
			::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text.GetData()), static_cast<int>(text.Len()),
				wide.data(), needed);
			return wide;
		}

		[[nodiscard]] String ToUtf8(const wchar_t* const wide)
		{
			if (wide == nullptr)
			{
				return String{};
			}
			const int needed{ ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr) };
			if (needed <= 1)
			{
				return String{};
			}
			std::string utf8(static_cast<std::size_t>(needed), '\0');
			::WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), needed, nullptr, nullptr);
			return String{ StringView{ reinterpret_cast<const char8_t*>(utf8.data()), static_cast<std::size_t>(needed - 1) } };
		}

		/** IShellItem → ファイルシステムパス(UTF-8)。 */
		[[nodiscard]] String PathOf(IShellItem* const item)
		{
			PWSTR wide{ nullptr };
			if (item == nullptr || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &wide)))
			{
				return String{};
			}
			String path{ ToUtf8(wide) };
			::CoTaskMemFree(wide);
			return path;
		}

		/** 共通設定(タイトル・フィルタ・初期フォルダ/ファイル名)。filterStorage はダイアログ表示中に生存させる。 */
		void Configure(IFileDialog& dialog, const FileDialogOptions& options,
			std::vector<std::wstring>& filterStorage, std::vector<COMDLG_FILTERSPEC>& specs, DWORD extraOptions)
		{
			DWORD flags{ 0 };
			if (SUCCEEDED(dialog.GetOptions(&flags)))
			{
				dialog.SetOptions(flags | FOS_FORCEFILESYSTEM | extraOptions);
			}
			if (!options.title.IsEmpty())
			{
				dialog.SetTitle(ToWide(options.title).c_str());
			}
			if (!options.filters.empty())
			{
				filterStorage.reserve(options.filters.size() * 2);
				for (const FileDialogFilter& filter : options.filters)
				{
					filterStorage.push_back(ToWide(filter.name));
					filterStorage.push_back(ToWide(filter.pattern));
				}
				for (std::size_t i{ 0 }; i < options.filters.size(); ++i)
				{
					specs.push_back(COMDLG_FILTERSPEC{ filterStorage[i * 2].c_str(), filterStorage[i * 2 + 1].c_str() });
				}
				dialog.SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
			}
			if (!options.defaultPath.IsEmpty())
			{
				IShellItem* folder{ nullptr };
				if (SUCCEEDED(::SHCreateItemFromParsingName(ToWide(options.defaultPath).c_str(), nullptr, IID_PPV_ARGS(&folder))))
				{
					dialog.SetFolder(folder);
					folder->Release();
				}
			}
			if (!options.defaultFileName.IsEmpty())
			{
				dialog.SetFileName(ToWide(options.defaultFileName).c_str());
			}
		}
	}

	MessageBoxResult WindowsApplication::ShowMessageBox(PlatformBaseWindow* const owner, const StringView title,
		const StringView text, const MessageBoxButtons buttons, const MessageBoxIcon icon)
	{
		if (IsUnattended())
		{
			ZEN_LOG(LogDialogs, Warning, u8"Unattended: skipped MessageBox '{Title}': {Text}", title, text);
			switch (buttons)
			{
			case MessageBoxButtons::Ok: return MessageBoxResult::Ok;
			case MessageBoxButtons::YesNo: return MessageBoxResult::No;
			case MessageBoxButtons::OkCancel:
			case MessageBoxButtons::YesNoCancel: return MessageBoxResult::Cancel;
			}
			return MessageBoxResult::Cancel;
		}

		UINT type{ 0 };
		switch (buttons)
		{
		case MessageBoxButtons::Ok: type |= MB_OK; break;
		case MessageBoxButtons::OkCancel: type |= MB_OKCANCEL; break;
		case MessageBoxButtons::YesNo: type |= MB_YESNO; break;
		case MessageBoxButtons::YesNoCancel: type |= MB_YESNOCANCEL; break;
		}
		switch (icon)
		{
		case MessageBoxIcon::None: break;
		case MessageBoxIcon::Information: type |= MB_ICONINFORMATION; break;
		case MessageBoxIcon::Warning: type |= MB_ICONWARNING; break;
		case MessageBoxIcon::Error: type |= MB_ICONERROR; break;
		case MessageBoxIcon::Question: type |= MB_ICONQUESTION; break;
		}
		const int result{ ::MessageBoxW(OwnerHwnd(owner), ToWide(text).c_str(), ToWide(title).c_str(), type) };
		switch (result)
		{
		case IDYES: return MessageBoxResult::Yes;
		case IDNO: return MessageBoxResult::No;
		case IDCANCEL: return MessageBoxResult::Cancel;
		default: return MessageBoxResult::Ok;
		}
	}

	bool WindowsApplication::ShowOpenFileDialog(const FileDialogOptions& options, TArray<String>& outPaths)
	{
		outPaths.Reset();
		if (SkipDialogWhenUnattended("OpenFileDialog", options.title))
		{
			return false;
		}
		IFileOpenDialog* dialog{ nullptr };
		if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
		{
			return false;
		}
		std::vector<std::wstring> filterStorage;
		std::vector<COMDLG_FILTERSPEC> specs;
		Configure(*dialog, options, filterStorage, specs, options.multiSelect ? FOS_ALLOWMULTISELECT : 0);
		bool ok{ false };
		if (SUCCEEDED(dialog->Show(OwnerHwnd(options.owner))))
		{
			IShellItemArray* items{ nullptr };
			if (SUCCEEDED(dialog->GetResults(&items)) && items != nullptr)
			{
				DWORD count{ 0 };
				items->GetCount(&count);
				for (DWORD i{ 0 }; i < count; ++i)
				{
					IShellItem* item{ nullptr };
					if (SUCCEEDED(items->GetItemAt(i, &item)) && item != nullptr)
					{
						outPaths.Add(PathOf(item));
						item->Release();
					}
				}
				items->Release();
				ok = !outPaths.IsEmpty();
			}
		}
		dialog->Release();
		return ok;
	}

	bool WindowsApplication::ShowSaveFileDialog(const FileDialogOptions& options, String& outPath)
	{
		if (SkipDialogWhenUnattended("SaveFileDialog", options.title))
		{
			return false;
		}
		IFileSaveDialog* dialog{ nullptr };
		if (FAILED(::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
		{
			return false;
		}
		std::vector<std::wstring> filterStorage;
		std::vector<COMDLG_FILTERSPEC> specs;
		Configure(*dialog, options, filterStorage, specs, FOS_OVERWRITEPROMPT);
		bool ok{ false };
		if (SUCCEEDED(dialog->Show(OwnerHwnd(options.owner))))
		{
			IShellItem* item{ nullptr };
			if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr)
			{
				outPath = PathOf(item);
				item->Release();
				ok = !outPath.IsEmpty();
			}
		}
		dialog->Release();
		return ok;
	}

	bool WindowsApplication::ShowFolderDialog(const FileDialogOptions& options, String& outPath)
	{
		if (SkipDialogWhenUnattended("FolderDialog", options.title))
		{
			return false;
		}
		IFileOpenDialog* dialog{ nullptr };
		if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
		{
			return false;
		}
		std::vector<std::wstring> filterStorage;
		std::vector<COMDLG_FILTERSPEC> specs;
		Configure(*dialog, options, filterStorage, specs, FOS_PICKFOLDERS);
		bool ok{ false };
		if (SUCCEEDED(dialog->Show(OwnerHwnd(options.owner))))
		{
			IShellItem* item{ nullptr };
			if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr)
			{
				outPath = PathOf(item);
				item->Release();
				ok = !outPath.IsEmpty();
			}
		}
		dialog->Release();
		return ok;
	}
}
