#include <ZnRhi/D3D12/DeviceD3D12.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include "ConvertersD3D12.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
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
		[[nodiscard]] const char* RemovedReasonToString(HRESULT reason)
		{
			switch (reason)
			{
			case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG (GPUがハングした。無限ループや不正なコマンドの可能性)";
			case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED (デバイスが取り外された/ドライバが更新された)";
			case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET (TDRによりデバイスがリセットされた)";
			case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR (ドライバ内部エラー)";
			case DXGI_ERROR_INVALID_CALL: return "DXGI_ERROR_INVALID_CALL (不正なAPI呼び出し)";
			case DXGI_ERROR_ACCESS_DENIED: return "DXGI_ERROR_ACCESS_DENIED";
			default: return "Unknown";
			}
		}

		[[nodiscard]] std::string BreadcrumbOpToString(D3D12_AUTO_BREADCRUMB_OP op)
		{
			switch (op)
			{
			case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
			case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
			case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
			case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
			case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
			case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "ExecuteIndirect";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "Dispatch";
			case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
			case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
			case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
			case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
			case D3D12_AUTO_BREADCRUMB_OP_BARRIER: return "Barrier";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "ClearDepthStencilView";
			case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "ClearUnorderedAccessView";
			case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "ResolveSubresource";
			case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH: return "DispatchMesh";
			case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return "DispatchRays";
			case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE: return "BuildRaytracingAS";
			default: return "Op(" + std::to_string(static_cast<int>(op)) + ")";
			}
		}

		[[nodiscard]] std::string AllocationTypeToString(D3D12_DRED_ALLOCATION_TYPE type)
		{
			switch (type)
			{
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE: return "CommandQueue";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return "CommandAllocator";
			case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return "PipelineState";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return "CommandList";
			case D3D12_DRED_ALLOCATION_TYPE_FENCE: return "Fence";
			case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return "DescriptorHeap";
			case D3D12_DRED_ALLOCATION_TYPE_HEAP: return "Heap";
			case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return "QueryHeap";
			case D3D12_DRED_ALLOCATION_TYPE_COMMAND_SIGNATURE: return "CommandSignature";
			case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return "Resource";
			case D3D12_DRED_ALLOCATION_TYPE_PASS: return "Pass";
			default: return "Type(" + std::to_string(static_cast<int>(type)) + ")";
			}
		}

		void AppendWide(std::string& out, const wchar_t* wide)
		{
			if (!wide)
			{
				return;
			}
			const TStringCast<char> narrow{ StrCast<char>(wide) };
			if (narrow.IsValid())
			{
				out += narrow.View();
			}
		}

		void AppendObjectName(std::string& out, const char* nameA, const wchar_t* nameW)
		{
			if (nameA)
			{
				out += nameA;
			}
			else if (nameW)
			{
				AppendWide(out, nameW);
			}
			else
			{
				out += "(無名)";
			}
		}

		void AppendBreadcrumbs(std::string& report, ID3D12DeviceRemovedExtendedData1* dred)
		{
			D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs{};
			if (FAILED(dred->GetAutoBreadcrumbsOutput1(&breadcrumbs)))
			{
				report += "ブレッドクラム情報なし(DREDが無効か、データが利用不可)。\n";
				return;
			}

			if (!breadcrumbs.pHeadAutoBreadcrumbNode)
			{
				report += "ブレッドクラムノードなし(ロスト時点で実行中・追跡中のコマンドリストが存在しなかった)。\n";
				return;
			}

			for (const D3D12_AUTO_BREADCRUMB_NODE1* node{ breadcrumbs.pHeadAutoBreadcrumbNode }; node; node = node->pNext)
			{
				const uint32_t lastCompleted{ node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0 };
				const uint32_t count{ node->BreadcrumbCount };

				// 完走した(または何も実行していない)コマンドリストは原因ではないので要約だけにする。
				const bool inFlight{ lastCompleted != 0 && lastCompleted != count };

				report += "\n[コマンドリスト] ";
				AppendObjectName(report, node->pCommandListDebugNameA, node->pCommandListDebugNameW);
				report += "  on ";
				AppendObjectName(report, node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW);
				report += "\n  進捗: " + std::to_string(lastCompleted) + " / " + std::to_string(count) + " ops";
				report += inFlight ? "  ★実行中にデバイスロスト\n" : (lastCompleted == count ? "  (完了)\n" : "  (未実行)\n");

				if (!inFlight || !node->pCommandHistory)
				{
					continue;
				}

				// 最後に完了したopの前後を表示する。PIXイベント(BeginEvent)の文脈文字列も併記する。
				const uint32_t begin{ lastCompleted > 8 ? lastCompleted - 8 : 0 };
				const uint32_t end{ (std::min)(count, lastCompleted + 8) };
				for (uint32_t i{ begin }; i < end; ++i)
				{
					report += (i == lastCompleted) ? "  >>> " : "      ";
					report += "[" + std::to_string(i) + "] " + BreadcrumbOpToString(node->pCommandHistory[i]);

					for (uint32_t c{ 0 }; c < node->BreadcrumbContextsCount; ++c)
					{
						if (node->pBreadcrumbContexts[c].BreadcrumbIndex == i)
						{
							report += "  \"";
							AppendWide(report, node->pBreadcrumbContexts[c].pContextString);
							report += "\"";
						}
					}
					if (i == lastCompleted)
					{
						report += "   <= ここまで完了。次のopの実行中か、それ以降でロスト";
					}
					report += "\n";
				}
			}
		}

		void AppendPageFault(std::string& report, ID3D12DeviceRemovedExtendedData1* dred)
		{
			D3D12_DRED_PAGE_FAULT_OUTPUT1 pageFault{};
			if (FAILED(dred->GetPageFaultAllocationOutput1(&pageFault)) || pageFault.PageFaultVA == 0)
			{
				report += "ページフォルト情報なし。\n";
				return;
			}

			char va[32];
			std::snprintf(va, sizeof(va), "0x%016llX", static_cast<unsigned long long>(pageFault.PageFaultVA));
			report += "フォルトしたGPU仮想アドレス: ";
			report += va;
			report += "\n";

			const auto appendAllocations = [&report](const char* title, const D3D12_DRED_ALLOCATION_NODE1* head)
			{
				report += title;
				if (!head)
				{
					report += "  (なし)\n";
					return;
				}
				for (const D3D12_DRED_ALLOCATION_NODE1* node{ head }; node; node = node->pNext)
				{
					report += "  - [" + AllocationTypeToString(node->AllocationType) + "] ";
					AppendObjectName(report, node->ObjectNameA, node->ObjectNameW);
					report += "\n";
				}
			};

			appendAllocations("このVA付近に存在するオブジェクト:\n", pageFault.pHeadExistingAllocationNode);
			appendAllocations("このVA付近で最近解放されたオブジェクト(use-after-freeの容疑者):\n", pageFault.pHeadRecentFreedAllocationNode);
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
		std::string report{};
		report.reserve(16 * 1024);

		report += "==================== GPU DEVICE REMOVED ====================\n";
		{
			char code[16];
			std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned int>(removedReason));
			report += "理由: ";
			report += RemovedReasonToString(removedReason);
			report += " (";
			report += code;
			report += ")\n";
		}
		report += "フレーム: " + std::to_string(_frameCount) + "\n";

		report += "\n---------- ブレッドクラム (GPUがどこまで実行したか) ----------\n";
		TRefCountPtr<ID3D12DeviceRemovedExtendedData1> dred{};
		if (SUCCEEDED(_device->QueryInterface(IID_PPV_ARGS(dred.GetInitAddress()))))
		{
			AppendBreadcrumbs(report, dred.Get());
			report += "\n---------- ページフォルト ----------\n";
			AppendPageFault(report, dred.Get());
		}
		else
		{
			report += "DREDインターフェースが取得できませんでした(DRED無効ビルド)。\n";
		}
		report += "=============================================================\n";

		// デバッガ・標準エラー・ファイルへ出力する。
		::OutputDebugStringA(report.c_str());
		std::fputs(report.c_str(), stderr);

		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const Path savedDirectory{ Paths::SavedDirectory() };
		files.MakeDirectoryTree(savedDirectory);
		const Path reportFilePath{ PathOps::Combine(savedDirectory, "GpuCrashReport.txt") };
		if (std::unique_ptr<IFileHandle> file{ files.OpenWrite(reportFilePath) })
		{
			file->Write(std::as_bytes(std::span{ report.data(), report.size() }));
		}

		if (PlatformMisc::IsDebuggerPresent())
		{
			PlatformMisc::DebugBreak();
		}
		std::abort();
	}
}
