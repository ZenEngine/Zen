#include "WindowsDropTarget.h"

#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnAppCore/Windows/WindowsApplication.h>

#include <shellapi.h>

namespace zen
{
	WindowsDropTarget::WindowsDropTarget(WindowsApplication& application, const HWND hWnd) noexcept
		: _application{ &application }
		, _hWnd{ hWnd }
	{
	}

	HRESULT WindowsDropTarget::QueryInterface(REFIID riid, void** object)
	{
		if (object == nullptr)
		{
			return E_POINTER;
		}
		if (riid == IID_IUnknown || riid == IID_IDropTarget)
		{
			*object = static_cast<IDropTarget*>(this);
			AddRef();
			return S_OK;
		}
		*object = nullptr;
		return E_NOINTERFACE;
	}

	ULONG WindowsDropTarget::AddRef()
	{
		return static_cast<ULONG>(::InterlockedIncrement(&_refCount));
	}

	ULONG WindowsDropTarget::Release()
	{
		const ULONG count{ static_cast<ULONG>(::InterlockedDecrement(&_refCount)) };
		if (count == 0)
		{
			delete this;
		}
		return count;
	}

	bool WindowsDropTarget::ExtractPaths(IDataObject* const data)
	{
		_paths.clear();
		_pathPointers.clear();
		if (data == nullptr)
		{
			return false;
		}
		FORMATETC format{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
		STGMEDIUM medium{};
		if (FAILED(data->GetData(&format, &medium)))
		{
			return false;
		}
		if (const HDROP drop{ static_cast<HDROP>(::GlobalLock(medium.hGlobal)) })
		{
			const UINT count{ ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) };
			for (UINT i{ 0 }; i < count; ++i)
			{
				const UINT length{ ::DragQueryFileW(drop, i, nullptr, 0) };
				std::wstring wide(static_cast<std::size_t>(length) + 1, L'\0');
				::DragQueryFileW(drop, i, wide.data(), length + 1);
				const int needed{ ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr) };
				std::u8string utf8(needed > 0 ? static_cast<std::size_t>(needed - 1) : 0, u8'\0');
				if (needed > 1)
				{
					::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, reinterpret_cast<char*>(utf8.data()), needed, nullptr, nullptr);
				}
				_paths.push_back(std::move(utf8));
			}
			::GlobalUnlock(medium.hGlobal);
		}
		::ReleaseStgMedium(&medium);
		for (const std::u8string& path : _paths)
		{
			_pathPointers.push_back(path.c_str());
		}
		return !_paths.empty();
	}

	bool WindowsDropTarget::Notify(const int kind, const POINTL point)
	{
		POINT client{ point.x, point.y };
		::ScreenToClient(_hWnd, &client);
		FileDragEvent event{};
		event.kind = static_cast<FileDragKind>(kind);
		event.x = static_cast<float>(client.x);
		event.y = static_cast<float>(client.y);
		event.paths = _pathPointers.data();
		event.pathCount = _pathPointers.size();
		return _application->DispatchFileDrag(_hWnd, event);
	}

	HRESULT WindowsDropTarget::DragEnter(IDataObject* const data, DWORD /*keyState*/, const POINTL point, DWORD* const effect)
	{
		_hasFiles = ExtractPaths(data);
		const bool accept{ _hasFiles && Notify(static_cast<int>(FileDragKind::Enter), point) };
		*effect = accept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
		return S_OK;
	}

	HRESULT WindowsDropTarget::DragOver(DWORD /*keyState*/, const POINTL point, DWORD* const effect)
	{
		const bool accept{ _hasFiles && Notify(static_cast<int>(FileDragKind::Over), point) };
		*effect = accept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
		return S_OK;
	}

	HRESULT WindowsDropTarget::DragLeave()
	{
		if (_hasFiles)
		{
			POINT cursor{};
			::GetCursorPos(&cursor);
			(void)Notify(static_cast<int>(FileDragKind::Leave), POINTL{ cursor.x, cursor.y });
		}
		_hasFiles = false;
		_paths.clear();
		_pathPointers.clear();
		return S_OK;
	}

	HRESULT WindowsDropTarget::Drop(IDataObject* const data, DWORD /*keyState*/, const POINTL point, DWORD* const effect)
	{
		if (!_hasFiles)
		{
			_hasFiles = ExtractPaths(data);
		}
		const bool accepted{ _hasFiles && Notify(static_cast<int>(FileDragKind::Drop), point) };
		*effect = accepted ? DROPEFFECT_COPY : DROPEFFECT_NONE;
		_hasFiles = false;
		_paths.clear();
		_pathPointers.clear();
		return S_OK;
	}
}
