#pragma once

#include <Windows.h>
#include <ole2.h>

#include <string>
#include <vector>

namespace zen
{
	class WindowsApplication;

	/**
	* OS ファイル D&D の受け口(IDropTarget、CF_HDROP のみ)。窓ごとに 1 つ RegisterDragDrop する。
	* パスは DragEnter で UTF-8 に変換して保持し、Over/Drop でリスナーへ渡す。
	* 受け入れ可否はリスナーの戻り値(true=DROPEFFECT_COPY)。
	*/
	class WindowsDropTarget final : public IDropTarget
	{
	public:
		WindowsDropTarget(WindowsApplication& application, HWND hWnd) noexcept;

		//--- IUnknown
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
		ULONG STDMETHODCALLTYPE AddRef() override;
		ULONG STDMETHODCALLTYPE Release() override;

		//--- IDropTarget
		HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keyState, POINTL point, DWORD* effect) override;
		HRESULT STDMETHODCALLTYPE DragOver(DWORD keyState, POINTL point, DWORD* effect) override;
		HRESULT STDMETHODCALLTYPE DragLeave() override;
		HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keyState, POINTL point, DWORD* effect) override;

	private:
		[[nodiscard]] bool ExtractPaths(IDataObject* data);
		[[nodiscard]] bool Notify(int kind, POINTL point);

		WindowsApplication* _application;
		HWND _hWnd;
		LONG _refCount{ 1 };
		std::vector<std::u8string> _paths;
		std::vector<const char8_t*> _pathPointers;
		bool _hasFiles{ false };
	};
}
