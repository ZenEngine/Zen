#include <ZnRhi/D3D12/DeviceD3D12.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include "ConvertersD3D12.h"
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Windows/WindowsMisc.h>

#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ZnCore/Containers/Span.h>
#include <memory>
#include <span>
#include <string>

/**
* DRED(Device Removed Extended Data)によるデバイスロスト診断。
*
* ポリシー: 回復は試みない。診断情報を収集してレポートを書き出し、プロセスを終了する。
* 中途半端な回復コードはテスト不能であり、AAAタイトルでも通常行わない。
*
* レポートには次が含まれる:
* - デバイスロストの理由(DXGI_ERROR_*)
* - 各コマンドリストのブレッドクラム: どのGPUコマンドまで実行が完了したか。
*   SetBreadcrumbContextEnablementによりPIXイベント名(=RenderGraphのパス名)も併記される。
* - ページフォルトのGPU仮想アドレスと、その付近に存在した/直前に解放されたオブジェクト名。
*/
namespace zen::rhi
{
	namespace
	{
		[[nodiscard]] const char8_t* RemovedReasonToString(HRESULT reason)
		{
			switch (reason)
			{
			case DXGI_ERROR_DEVICE_HUNG: return u8"DXGI_ERROR_DEVICE_HUNG (GPUがハングした。無限ループや不正なコマンドの可能性)";
			case DXGI_ERROR_DEVICE_REMOVED: return u8"DXGI_ERROR_DEVICE_REMOVED (デバイスが取り外された/ドライバが更新された)";
			case DXGI_ERROR_DEVICE_RESET: return u8"DXGI_ERROR_DEVICE_RESET (TDRによりデバイスがリセットされた)";
			case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return u8"DXGI_ERROR_DRIVER_INTERNAL_ERROR (ドライバ内部エラー)";
			case DXGI_ERROR_INVALID_CALL: return u8"DXGI_ERROR_INVALID_CALL (不正なAPI呼び出し)";
			case DXGI_ERROR_ACCESS_DENIED: return u8"DXGI_ERROR_ACCESS_DENIED";
			default: return u8"Unknown";
			}
		}

		// 整数→String(char8_t)。std::to_stringはchar列なのでビュー経由で橋渡しする。
		template<typename T>
		[[nodiscard]] String ToStr(T value)
		{
			return String{ AsUtf8(std::to_string(value).c_str()) };
		}

		[[nodiscard]] String BreadcrumbOpToString(D3D12_AUTO_BREADCRUMB_OP op)
		{
			switch (op)
			{
			case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return u8"SetMarker";
			case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return u8"BeginEvent";
			case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return u8"EndEvent";
			case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return u8"DrawInstanced";
			case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return u8"DrawIndexedInstanced";
			case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return u8"ExecuteIndirect";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return u8"Dispatch";
			case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return u8"CopyBufferRegion";
			case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return u8"CopyTextureRegion";
			case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return u8"CopyResource";
			case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return u8"ResourceBarrier";
			case D3D12_AUTO_BREADCRUMB_OP_BARRIER: return u8"Barrier";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return u8"ClearRenderTargetView";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return u8"ClearDepthStencilView";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return u8"ClearUnorderedAccessView";
			case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return u8"ResolveSubresource";
			case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return u8"Present";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH: return u8"DispatchMesh";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return u8"DispatchRays";
			case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE: return u8"BuildRaytracingAS";
			default: return String{ u8"Op(" } + ToStr(static_cast<int>(op)) + u8")";
			}
		}

		[[nodiscard]] String AllocationTypeToString(D3D12_DRED_ALLOCATION_TYPE type)
		{
			switch (type)
			{
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE: return u8"CommandQueue";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return u8"CommandAllocator";
			case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return u8"PipelineState";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return u8"CommandList";
			case D3D12_DRED_ALLOCATION_TYPE_FENCE: return u8"Fence";
			case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return u8"DescriptorHeap";
			case D3D12_DRED_ALLOCATION_TYPE_HEAP: return u8"Heap";
			case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return u8"QueryHeap";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_SIGNATURE: return u8"CommandSignature";
			case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return u8"Resource";
			case D3D12_DRED_ALLOCATION_TYPE_PASS: return u8"Pass";
			default: return String{ u8"Type(" } + ToStr(static_cast<int>(type)) + u8")";
			}
		}

		void AppendWide(String& out, const wchar_t* wide)
		{
			if (!wide)
			{
				return;
			}
			const TStringCast<char8_t> narrow{ StrCast<char8_t>(wide) };
			if (narrow.IsValid())
			{
				out += narrow.View();
			}
		}

		void AppendObjectName(String& out, const char* nameA, const wchar_t* nameW)
		{
			if (nameA)
			{
				out += AsUtf8(nameA);
			}
			else if (nameW)
			{
				AppendWide(out, nameW);
			}
			else
			{
				out += u8"(無名)";
			}
		}

		void AppendBreadcrumbs(String& report, ID3D12DeviceRemovedExtendedData1* dred)
		{
			D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs{};
			if (FAILED(dred->GetAutoBreadcrumbsOutput1(&breadcrumbs)))
			{
				report += u8"ブレッドクラム情報なし(DREDが無効か、データが利用不可)。\n";
				return;
			}

			if (!breadcrumbs.pHeadAutoBreadcrumbNode)
			{
				report += u8"ブレッドクラムノードなし(ロスト時点で実行中・追跡中のコマンドリストが存在しなかった)。\n";
				return;
			}

			for (const D3D12_AUTO_BREADCRUMB_NODE1* node{ breadcrumbs.pHeadAutoBreadcrumbNode }; node; node = node->pNext)
			{
				const uint32_t lastCompleted{ node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0 };
				const uint32_t count{ node->BreadcrumbCount };

				// 完走した(または何も実行していない)コマンドリストは原因ではないので要約だけにする。
				const bool inFlight{ lastCompleted != 0 && lastCompleted != count };

				report += u8"\n[コマンドリスト] ";
				AppendObjectName(report, node->pCommandListDebugNameA, node->pCommandListDebugNameW);
				report += u8"  on ";
				AppendObjectName(report, node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW);
				report += String{ u8"\n  進捗: " } + ToStr(lastCompleted) + u8" / " + ToStr(count) + u8" ops";
				report += inFlight ? u8"  ★実行中にデバイスロスト\n" : (lastCompleted == count ? u8"  (完了)\n" : u8"  (未実行)\n");

				if (!inFlight || !node->pCommandHistory)
				{
					continue;
				}

				// 最後に完了したopの前後を表示する。PIXイベント(BeginEvent)の文脈文字列も併記する。
				const uint32_t begin{ lastCompleted > 8 ? lastCompleted - 8 : 0 };
				const uint32_t end{ (std::min)(count, lastCompleted + 8) };
				for (uint32_t i{ begin }; i < end; ++i)
				{
					report += (i == lastCompleted) ? u8"  >>> " : u8"      ";
					report += String{ u8"[" } + ToStr(i) + u8"] " + BreadcrumbOpToString(node->pCommandHistory[i]);

					for (uint32_t c{ 0 }; c < node->BreadcrumbContextsCount; ++c)
					{
						if (node->pBreadcrumbContexts[c].BreadcrumbIndex == i)
						{
							report += u8"  \"";
							AppendWide(report, node->pBreadcrumbContexts[c].pContextString);
							report += u8"\"";
						}
					}
					if (i == lastCompleted)
					{
						report += u8"   <= ここまで完了。次のopの実行中か、それ以降でロスト";
					}
					report += u8"\n";
				}
			}
		}

		void AppendPageFault(String& report, ID3D12DeviceRemovedExtendedData1* dred)
		{
			D3D12_DRED_PAGE_FAULT_OUTPUT1 pageFault{};
			if (FAILED(dred->GetPageFaultAllocationOutput1(&pageFault)) || pageFault.PageFaultVA == 0)
			{
				report += u8"ページフォルト情報なし。\n";
				return;
			}

			char va[32];
			std::snprintf(va, sizeof(va), "0x%016llX", static_cast<unsigned long long>(pageFault.PageFaultVA));
			report += u8"フォルトしたGPU仮想アドレス: ";
			report += AsUtf8(va);
			report += u8"\n";

			const auto appendAllocations = [&report](const char8_t* title, const D3D12_DRED_ALLOCATION_NODE1* head)
			{
				report += title;
				if (!head)
				{
					report += u8"  (なし)\n";
					return;
				}
				for (const D3D12_DRED_ALLOCATION_NODE1* node{ head }; node; node = node->pNext)
				{
					report += String{ u8"  - [" } + AllocationTypeToString(node->AllocationType) + u8"] ";
					AppendObjectName(report, node->ObjectNameA, node->ObjectNameW);
					report += u8"\n";
				}
			};

			appendAllocations(u8"このVA付近に存在するオブジェクト:\n", pageFault.pHeadExistingAllocationNode);
			appendAllocations(u8"このVA付近で最近解放されたオブジェクト(use-after-freeの容疑者):\n", pageFault.pHeadRecentFreedAllocationNode);
		}
	}

	void DeviceD3D12::CheckDeviceRemoved()
	{
		const HRESULT reason{ _device->GetDeviceRemovedReason() };
		if (SUCCEEDED(reason))
		{
			return;
		}
		ReportDeviceRemovedAndAbort(reason);
	}

	void DeviceD3D12::ReportDeviceRemovedAndAbort(HRESULT removedReason)
	{
		String report{};
		report.reserve(16 * 1024);

		report += u8"==================== GPU DEVICE REMOVED ====================\n";
		{
			char code[16];
			std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned int>(removedReason));
			report += u8"理由: ";
			report += RemovedReasonToString(removedReason);
			report += u8" (";
			report += AsUtf8(code);
			report += u8")\n";
		}
		report += String{ u8"フレーム: " } + ToStr(_frameCount) + u8"\n";

		report += u8"\n---------- ブレッドクラム (GPUがどこまで実行したか) ----------\n";
		TRefCountPtr<ID3D12DeviceRemovedExtendedData1> dred{};
		if (SUCCEEDED(_device->QueryInterface(IID_PPV_ARGS(dred.GetInitAddress()))))
		{
			AppendBreadcrumbs(report, dred.Get());
			report += u8"\n---------- ページフォルト ----------\n";
			AppendPageFault(report, dred.Get());
		}
		else
		{
			report += u8"DREDインターフェースが取得できませんでした(DRED無効ビルド)。\n";
		}
		report += u8"=============================================================\n";

		// デバッガ・標準エラー・ファイルへ出力する。
		// OutputDebugStringWへ渡すためUTF-8レポートをUTF-16へ変換する(A版は内部でACP変換し化けるため)。
		::OutputDebugStringW(StrCast<wchar_t>(report).Get());
		PlatformMisc::WriteToStdErr(std::u8string_view{ report.c_str(), report.Len() }); // コンソールでも化けない

		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const Path savedDirectory{ Paths::SavedDirectory() };
		files.MakeDirectoryTree(savedDirectory);
		const Path reportFilePath{ PathOps::Combine(savedDirectory, u8"GpuCrashReport.txt") };
		if (std::unique_ptr<IFileHandle> file{ files.OpenWrite(reportFilePath) })
		{
			file->Write(std::as_bytes(Span{ report.data(), report.size() }));
		}

		if (PlatformMisc::IsDebuggerPresent())
		{
			PlatformMisc::DebugBreak();
		}
		std::abort();
	}
}
