#include <ZnRhi/D3D12/DeviceD3D12.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/D3D12/CommandContextD3D12.h>
#include <ZnRhi/D3D12/SwapChainD3D12.h>
#include <ZnRhi/Rhi.h>
#include <ZnRhi/RhiGpuProfiling.h>
#include "ConvertersD3D12.h"
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Misc/Unattended.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <cstdio>
#include <filesystem>
#include <climits>
#include <dxgi1_6.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <vector>

#if defined(USE_PIX)
#include <pix3.h>
#endif

// tracy::CreateD3D12Context 等は RhiGpuProfiling.h が TracyD3D12.hpp を警告抑制付きで include 済み。

// Agility SDK の宣言(D3D12SDKVersion/D3D12SDKPath)は EXE 側の ZEN_IMPLEMENT_APPLICATION が持つ
// (ローダーは EXE のエクスポートしか見ない。ModuleManager.h)。

namespace zen::rhi
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRhiMemory, Info, All);
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRhiDevice, Info, All);

	namespace
	{
		/** アダプタの情報(名前・ID・ドライバ版数・メモリ量)。 */
		[[nodiscard]] AdapterInfo QueryAdapterInfo(IDXGIAdapter3& adapter)
		{
			AdapterInfo info{};
			DXGI_ADAPTER_DESC2 desc{};
			if (FAILED(adapter.GetDesc2(&desc)))
			{
				return info;
			}
			const TStringCast<char8_t> name{ StrCast<char8_t>(desc.Description) };
			if (name.IsValid())
			{
				const size_t length{ (std::min)(name.Length(), std::size(info.name) - 1) };
				std::memcpy(info.name, name.Get(), length * sizeof(char8_t));
				info.name[length] = u8'\0';
			}
			info.vendorId = desc.VendorId;
			info.vendor = GpuVendorFromId(desc.VendorId);
			info.deviceId = desc.DeviceId;
			info.subSystemId = desc.SubSysId;
			info.revision = desc.Revision;
			info.dedicatedVideoMemoryBytes = desc.DedicatedVideoMemory;
			info.dedicatedSystemMemoryBytes = desc.DedicatedSystemMemory;
			info.sharedSystemMemoryBytes = desc.SharedSystemMemory;
			// ユーザーモードドライバの版数(IDXGIDevice を問い合わせたときだけ返る。上位から a.b.c.d の 16bit ずつ)。
			LARGE_INTEGER umdVersion{};
			if (SUCCEEDED(adapter.CheckInterfaceSupport(__uuidof(IDXGIDevice), &umdVersion)))
			{
				const uint64_t v{ static_cast<uint64_t>(umdVersion.QuadPart) };
				info.driverVersion[0] = static_cast<uint16_t>(v >> 48);
				info.driverVersion[1] = static_cast<uint16_t>(v >> 32);
				info.driverVersion[2] = static_cast<uint16_t>(v >> 16);
				info.driverVersion[3] = static_cast<uint16_t>(v);
			}
			return info;
		}

		/** ログ用のドライバ版数(a.b.c.d。NVIDIA はユーザー向けの版数を併記)。 */
		[[nodiscard]] String FormatDriverVersion(const AdapterInfo& info)
		{
			if (!info.HasDriverVersion())
			{
				return String{ u8"不明" };
			}
			char text[64]{};
			int32_t length{ std::snprintf(text, sizeof(text), "%u.%u.%u.%u",
				static_cast<uint32_t>(info.driverVersion[0]), static_cast<uint32_t>(info.driverVersion[1]),
				static_cast<uint32_t>(info.driverVersion[2]), static_cast<uint32_t>(info.driverVersion[3])) };
			if (const uint32_t nvidia{ info.NvidiaDisplayVersionTimes100() }; nvidia != 0 && length > 0)
			{
				length += std::snprintf(text + length, sizeof(text) - static_cast<size_t>(length), " (NVIDIA %u.%02u)", nvidia / 100, nvidia % 100);
			}
			return String{ reinterpret_cast<const char8_t*>(text) };
		}
		constexpr uint8_t NumQueues{ static_cast<uint8_t>(CommandQueueType::Count) };
		constexpr uint64_t TransientChunkSize{ 16 * 1024 * 1024 };
		/** これ以上の確保で予算を超えたら名前付きで警告する(大きい連続ブロックほど VidMM が VRAM に置けず退避が長引く)。 */
		constexpr uint64_t LargeAllocationWarnBytes{ 32ull * 1024 * 1024 };

		[[nodiscard]] constexpr D3D12_RESIDENCY_PRIORITY ToD3D12ResidencyPriority(const ResidencyPriority priority) noexcept
		{
			return priority == ResidencyPriority::High ? D3D12_RESIDENCY_PRIORITY_HIGH : D3D12_RESIDENCY_PRIORITY_NORMAL;
		}

		/**
		* D3D12MA 経由でリソースを確保する(旧 CreateCommittedResource3 経路の共通化)。
		* D3D12MA がヒープタイプ別の既定プール(64MB ブロック)へサブアロケートし、大きいものだけ専用ヒープになる
		* (1 リソース = 1 ヒープだった committed に比べ、生成コストと 64KB 粒度の無駄が減る)。
		* 成功時は allocation と resource の両方を受け取る。両方の参照を手放して初めてメモリが解放される
		* (遅延解放エントリには両方を積むこと)。
		* pool = カスタムプール(null = heapType の既定プール。指定時のヒープタイプはプール側の値)。
		*/
		[[nodiscard]] HRESULT AllocateResource(
			D3D12MA::Allocator& allocator,
			D3D12_HEAP_TYPE heapType,
			const D3D12_RESOURCE_DESC1& resourceDesc,
			D3D12_BARRIER_LAYOUT initialLayout,
			const D3D12_CLEAR_VALUE* clearValue,
			const char8_t* debugName,
			TRefCountPtr<D3D12MA::Allocation>& outAllocation,
			TRefCountPtr<ID3D12Resource>& outResource,
			D3D12MA::Pool* pool = nullptr)
		{
			D3D12MA::ALLOCATION_DESC allocationDesc{};
			allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_NONE;
			allocationDesc.HeapType = heapType;
			allocationDesc.ExtraHeapFlags = D3D12_HEAP_FLAG_NONE;
			allocationDesc.CustomPool = pool;

			outAllocation = nullptr;
			outResource = nullptr;
			const HRESULT hr{ allocator.CreateResource3(
				&allocationDesc,
				&resourceDesc,
				initialLayout,
				clearValue,
				0,
				nullptr,
				outAllocation.GetInitAddress(),
				IID_PPV_ARGS(outResource.GetInitAddress())) };
			if (FAILED(hr))
			{
				return hr;
			}

			// リソース名は DRED/PIX 用、Allocation 名は D3D12MA の統計 JSON(BuildStatsString)用。
			d3d12::SetDebugObjectName(outResource.Get(), debugName);
			if (debugName)
			{
				const TStringCast<wchar_t> wideName{ StrCast<wchar_t>(debugName) };
				if (wideName.IsValid())
				{
					outAllocation->SetName(wideName.Get());
				}
			}
			return hr;
		}

		/**
		* PSO サブオブジェクトストリームの 1 要素(型タグ + 値。各要素は void* 境界に整列する)。
		* メッシュシェーダ PSO は CreatePipelineState(ストリーム)経由でしか作れないため、この形が要る。
		*
		* C4324(整列指定子でパディングされた)は **D3D12 がそのパディングを要求している**ので局所抑制する。
		*/
#pragma warning(push)
#pragma warning(disable : 4324)
		template<typename TValue, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE SubobjectType>
		struct alignas(void*) PipelineStreamSubobject final
		{
			D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type{ SubobjectType };
			TValue value{};
		};

		/** MS(+ 任意の AS)+ PS の PSO ストリーム。AS 未使用時は空バイトコードのまま置く。 */
		struct MeshPipelineStream final
		{
			PipelineStreamSubobject<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> rootSignature{};
			PipelineStreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS> amplificationShader{};
			PipelineStreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS> meshShader{};
			PipelineStreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS> pixelShader{};
			PipelineStreamSubobject<D3D12_BLEND_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND> blend{};
			PipelineStreamSubobject<UINT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK> sampleMask{};
			PipelineStreamSubobject<D3D12_RASTERIZER_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER> rasterizer{};
			PipelineStreamSubobject<D3D12_DEPTH_STENCIL_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL> depthStencil{};
			PipelineStreamSubobject<D3D12_RT_FORMAT_ARRAY, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> rtvFormats{};
			PipelineStreamSubobject<DXGI_FORMAT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT> dsvFormat{};
			PipelineStreamSubobject<DXGI_SAMPLE_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC> sampleDesc{};
			// メッシュ PSO にもトポロジ型はある(省略 = UNDEFINED)。省略すると ID3D12PipelineLibrary::LoadPipeline の照合で
			// 「記述が一致しない」になり、保存した PSO が当たらない(2026-10-06 実測)。Zen のメッシュシェーダは全部 outputtopology("triangle")。
			PipelineStreamSubobject<D3D12_PRIMITIVE_TOPOLOGY_TYPE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY> topology{};
		};
#pragma warning(pop)


#if ZEN_BUILD_DEBUG
		/** デバッグレイヤーのメッセージをstderrへ転送する(デバッガなしでも警告が見えるように)。 */
		void __stdcall OnD3D12DebugMessage(
			D3D12_MESSAGE_CATEGORY /*category*/,
			D3D12_MESSAGE_SEVERITY severity,
			D3D12_MESSAGE_ID /*id*/,
			LPCSTR description,
			void* /*context*/)
		{
			const char* severityName{ nullptr };
			switch (severity)
			{
			case D3D12_MESSAGE_SEVERITY_CORRUPTION: severityName = "CORRUPTION"; break;
			case D3D12_MESSAGE_SEVERITY_ERROR: severityName = "ERROR"; break;
			case D3D12_MESSAGE_SEVERITY_WARNING: severityName = "WARNING"; break;
			default: return; // INFO以下はノイズになるので出さない。
			}
			std::fprintf(stderr, "[D3D12 %s] %s\n", severityName, description ? description : "");
			// エディタ埋め込み起動では stderr が捨てられるため、DRED レポートと同じ Saved 配下へ同期追記する
			// (break-on-error で直後に落ちてもメッセージが残る)。
			{
				const Path savedDirectory{ Paths::SavedDirectory() };
				std::filesystem::path filePath{ std::u8string_view{ savedDirectory.GetData(), savedDirectory.Len() } };
				filePath /= "D3D12DebugMessages.txt";
				if (std::FILE* file{ nullptr }; ::_wfopen_s(&file, filePath.c_str(), L"ab") == 0 && file != nullptr)
				{
					std::fprintf(file, "[D3D12 %s] %s\n", severityName, description ? description : "");
					std::fclose(file);
				}
			}
			// 無人実行でデバッガが無いときは SetBreakOnSeverity を張らない(EnableBreakOnD3D12Error)。
			// 代わりにここで Check 失敗として止める: 呼び出し元の API 上で失敗が確定し、例外を投げないので
			// SDKLayers 内部のロックを握ったまま巻き戻される(→ 次のデバイス生成で永久待ち)ことがない。
			if (severity <= D3D12_MESSAGE_SEVERITY_ERROR && IsUnattended() && !PlatformMisc::IsDebuggerPresent())
			{
				ReportAssertionFailure(AssertionKind::Check, "D3D12 validation", std::source_location::current(),
					u8"[D3D12 %s] %s", severityName, description ? description : "");
			}
		}
#endif

		void EnableBreakOnD3D12Error(ID3D12Device* d3d12Device)
		{
#if ZEN_BUILD_DEBUG
			// デバッガ無しの無人実行では break(RaiseException 0x87a)させない。例外が SDKLayers の検証フレームを
			// 巻き戻すと内部ロックが残り、GoogleTest が捕捉して次テストへ進んだ瞬間にハングするため。
			// その場合の失敗判定は OnD3D12DebugMessage が行う。
			const bool breakOnError{ !IsUnattended() || PlatformMisc::IsDebuggerPresent() };
			TRefCountPtr<ID3D12InfoQueue> infoQueue{};
			if (breakOnError && SUCCEEDED(d3d12Device->QueryInterface(infoQueue.GetInitAddress())))
			{
				infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, true);
				infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, true);
			}

			// 971 LOADPIPELINE_NAMENOTFOUND は抑制する: PipelineLibrary の Load は「無ければ作って入れる」の問い合わせなので、
			// 外れ(名前が無い)は正常な動き(Docs/Design/PipelineLibrary.md)。972 LOADPIPELINE_INVALIDDESC(同名で記述が違う)は残す。
			{
				TRefCountPtr<ID3D12InfoQueue> filterQueue{};
				if (SUCCEEDED(d3d12Device->QueryInterface(filterQueue.GetInitAddress())))
				{
					D3D12_MESSAGE_ID denyIds[]{ D3D12_MESSAGE_ID_LOADPIPELINE_NAMENOTFOUND };
					D3D12_INFO_QUEUE_FILTER filter{};
					filter.DenyList.NumIDs = static_cast<UINT>(std::size(denyIds));
					filter.DenyList.pIDList = denyIds;
					filterQueue->AddStorageFilterEntries(&filter);
				}
			}

			// 1356 NON_OPTIMAL_BARRIER_ONLY_EXECUTE_COMMAND_LISTS(バリアだけのコマンドリスト)は抑制しない。RenderGraph のエピローグは
			// リソースを最後に使ったキューの末尾へ入る(末尾が async compute のグラフも含む。RenderGraph::Execute)ので、出たら不具合として扱う。
			// テストやツールの「遷移だけの提出」はコピー等と同じリストへ入れること。

			// 警告以上をstderrにも流す(OutputDebugStringはデバッグレイヤー自身が行う)。
			TRefCountPtr<ID3D12InfoQueue1> infoQueue1{};
			if (SUCCEEDED(d3d12Device->QueryInterface(infoQueue1.GetInitAddress())))
			{
				DWORD cookie{ 0 };
				infoQueue1->RegisterMessageCallback(&OnD3D12DebugMessage, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
				infoQueue1->SetMuteDebugOutput(false);
			}
#else
			(void)d3d12Device;
#endif
		}

		/**
		* 機能フロア: SM6.6 / ResourceBindingTier3 / EnhancedBarriers / **MeshShaderTier1**。
		* 満たさないハードウェアはサポートしない(caps 分岐を作らず、経路を 1 本に保つための線引き)。
		* メッシュシェーダは VisBuffer ラスタの唯一の経路なので、任意機能ではなくフロアに入れている。
		*/
		[[nodiscard]] bool MeetsFeatureFloor(ID3D12Device* device)
		{
			D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{ D3D_SHADER_MODEL_6_6 };
			if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)))
				|| shaderModel.HighestShaderModel < D3D_SHADER_MODEL_6_6)
			{
				return false;
			}

			D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
			if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
				|| options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_3
				|| options.ResourceHeapTier < D3D12_RESOURCE_HEAP_TIER_2 // 1つのヒープに全リソースタイプを配置するため。
				// テクスチャストリーミングの予約テクスチャ: 未マップのタイルの読み出しが 0 と定義され、
				// Sample の LOD クランプが使える(Tier 1 は未定義)。メッシュシェーダ対応 GPU は全て満たす。
				|| options.TiledResourcesTier < D3D12_TILED_RESOURCES_TIER_2)
			{
				return false;
			}

			D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
			if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof(options12)))
				|| !options12.EnhancedBarriersSupported)
			{
				return false;
			}

			D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
			if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7)))
				|| options7.MeshShaderTier < D3D12_MESH_SHADER_TIER_1)
			{
				return false;
			}

			return true;
		}

		[[nodiscard]] constexpr D3D12_RESOURCE_DIMENSION ToD3D12Dimension(TextureDimension dimension)
		{
			switch (dimension)
			{
			case TextureDimension::Texture1D: return D3D12_RESOURCE_DIMENSION_TEXTURE1D;
			case TextureDimension::Texture3D: return D3D12_RESOURCE_DIMENSION_TEXTURE3D;
			case TextureDimension::Texture2D:
			default:                          return D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			}
		}

		[[nodiscard]] D3D12_STATIC_SAMPLER_DESC MakeStaticSampler(const StaticSamplerDesc& desc)
		{
			D3D12_FILTER filter{};
			switch (desc.filter)
			{
			case StaticSamplerFilter::Point:            filter = D3D12_FILTER_MIN_MAG_MIP_POINT; break;
			case StaticSamplerFilter::Aniso:            filter = D3D12_FILTER_ANISOTROPIC; break;
			case StaticSamplerFilter::ComparisonLinear: filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; break;
			case StaticSamplerFilter::Linear:
			default:                                    filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; break;
			}

			D3D12_TEXTURE_ADDRESS_MODE addressMode{};
			switch (desc.address)
			{
			case StaticSamplerAddress::Wrap:        addressMode = D3D12_TEXTURE_ADDRESS_MODE_WRAP; break;
			case StaticSamplerAddress::Mirror:      addressMode = D3D12_TEXTURE_ADDRESS_MODE_MIRROR; break;
			case StaticSamplerAddress::BorderWhite: addressMode = D3D12_TEXTURE_ADDRESS_MODE_BORDER; break;
			case StaticSamplerAddress::Clamp:
			default:                                addressMode = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; break;
			}

			const bool isComparison{ desc.filter == StaticSamplerFilter::ComparisonLinear };
			return D3D12_STATIC_SAMPLER_DESC
			{
				.Filter = filter,
				.AddressU = addressMode,
				.AddressV = addressMode,
				.AddressW = addressMode,
				.MipLODBias = 0.0f,
				.MaxAnisotropy = (desc.filter == StaticSamplerFilter::Aniso) ? 16u : 1u,
				.ComparisonFunc = isComparison ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_NEVER,
				.BorderColor = (desc.address == StaticSamplerAddress::BorderWhite)
					? D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE : D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
				.MinLOD = 0.0f,
				.MaxLOD = D3D12_FLOAT32_MAX,
				.ShaderRegister = desc.shaderRegister,
				.RegisterSpace = 0,
				.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL
			};
		}
	}

	//----------------------------------------------------------------------
	// TransientAllocatorD3D12
	//----------------------------------------------------------------------

	TransientAllocation TransientAllocatorD3D12::Allocate(DeviceD3D12& device, uint64_t sizeInBytes, uint64_t alignment)
	{
		ZEN_EXPECTS(alignment > 0 && (alignment & (alignment - 1)) == 0);

		for (;;)
		{
			// 公開済みチャンクを CAS で確保(複数記録スレッドから並列に呼ばれる)。
			const uint32_t chunkCount{ _chunkCount.load(std::memory_order::acquire) };
			for (uint32_t chunkIndex{ 0 }; chunkIndex < chunkCount; ++chunkIndex)
			{
				Chunk& chunk{ *_chunks[chunkIndex] };
				uint64_t oldOffset{ chunk.offset.load(std::memory_order::relaxed) };
				for (;;)
				{
					const uint64_t alignedOffset{ (oldOffset + alignment - 1) & ~(alignment - 1) };
					const uint64_t newOffset{ alignedOffset + sizeInBytes };
					if (newOffset > chunk.size)
					{
						break; // このチャンクは満杯 → 次へ
					}
					if (chunk.offset.compare_exchange_weak(oldOffset, newOffset,
						std::memory_order::acq_rel, std::memory_order::relaxed))
					{
						return TransientAllocation
						{
							.cpuAddress = chunk.cpuBase + alignedOffset,
							.gpuAddress = chunk.gpuBase + alignedOffset,
							.srvIndex = chunk.srvIndex,
							.offsetInBytes = static_cast<uint32_t>(alignedOffset),
							.buffer = chunk.buffer
						};
					}
					// CAS 失敗 = oldOffset が更新されている → 再計算
				}
			}

			// 全チャンク満杯 → 成長(稀・mutex 下)。他スレッドが先に成長させていたら再試行。
			std::lock_guard lock{ _growthMutex };
			if (_chunkCount.load(std::memory_order::relaxed) != chunkCount)
			{
				continue;
			}
			ZEN_ASSERT_MSG(chunkCount < kMaxChunks, u8"トランジェントチャンク上限(kMaxChunks)超過");

			const uint64_t chunkSize{ (std::max)(TransientChunkSize, sizeInBytes) };

			const D3D12_RESOURCE_DESC1 bufferDesc
			{
				.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
				.Alignment = 0,
				.Width = chunkSize,
				.Height = 1,
				.DepthOrArraySize = 1,
				.MipLevels = 1,
				.Format = DXGI_FORMAT_UNKNOWN,
				.SampleDesc = {.Count = 1, .Quality = 0 },
				.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
				.Flags = D3D12_RESOURCE_FLAG_NONE,
				.SamplerFeedbackMipRegion = {}
			};

			auto chunk{ std::make_unique<Chunk>() };
			// 記録スレッドから呼ばれるが、D3D12MA::Allocator は内部同期済み(SINGLETHREADED フラグは使っていない)。
			[[maybe_unused]] const HRESULT hr{ AllocateResource(
				*device.GetAllocator(),
				D3D12_HEAP_TYPE_UPLOAD,
				bufferDesc,
				D3D12_BARRIER_LAYOUT_UNDEFINED, // バッファにレイアウトはない。
				nullptr,
				u8"TransientAllocatorChunk",
				chunk->allocation,
				chunk->resource) };
			ZEN_ASSERT(SUCCEEDED(hr));

			void* mapped{ nullptr };
			chunk->resource->Map(0, nullptr, &mapped);
			chunk->cpuBase = static_cast<uint8_t*>(mapped);
			chunk->gpuBase = chunk->resource->GetGPUVirtualAddress();
			chunk->size = chunkSize;
			chunk->offset.store(0, std::memory_order::relaxed); // 確保はループ先頭の CAS 経路で行う

			// チャンク全体を見るraw SRV。シェーダがトランジェントメモリを
			// ByteAddressBufferとして読めるようにする(頂点プリング等)。
			{
				const D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
				{
					.Format = DXGI_FORMAT_R32_TYPELESS,
					.ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
					.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
					.Buffer =
					{
						.FirstElement = 0,
						.NumElements = static_cast<UINT>(chunkSize / 4),
						.StructureByteStride = 0,
						.Flags = D3D12_BUFFER_SRV_FLAG_RAW
					}
				};
				chunk->srvIndex = device.GetBindlessResourceHeap().AllocateIndex();
				device.GetD3D12Device()->CreateShaderResourceView(chunk->resource.Get(), &srvDesc,
					device.GetBindlessResourceHeap().GetCpuHandle(chunk->srvIndex));
			}
			// チャンクをバッファハンドルとしても公開する(トランジェント確保をコピー元に使うため。
			// 由来: NoGraphicsAPI の copy_memory_to_texture が GpuRange = 任意のアドレス範囲を受ける設計。
			// D3D12 のコピーは ID3D12Resource を要求するため、Zen はチャンク単位でハンドルを与える形で同じ使い勝手を得る)。
			// ハンドルプールは資源所有スレッド専用なので、成長は mutex 下でもスレッドを検証する。
			chunk->buffer = device.RegisterTransientChunk(chunk->resource.Get(), chunkSize, chunk->srvIndex, chunk->cpuBase);

			_chunks[chunkCount] = std::move(chunk);
			_chunkCount.store(chunkCount + 1, std::memory_order::release); // 公開(以後の acquire 読みで可視)

			// 2 本目以降の成長は「そのフレームの瞬間需要」でリング全周に残り続ける(reset は offset のみ)。
			// 縮小/分離ポリシー導入の判断材料として、成長イベントと確保合計を記録する(稀・mutex 下)。
			if (chunkCount > 0)
			{
				uint64_t reservedBytes{ 0 };
				for (uint32_t chunkIndex{ 0 }; chunkIndex <= chunkCount; ++chunkIndex)
				{
					reservedBytes += _chunks[chunkIndex]->size;
				}
				constexpr uint64_t kMB{ 1024ull * 1024ull };
				ZEN_LOG(LogRhiMemory, Info,
					u8"トランジェントチャンク成長: {Count} 本目 ({ChunkMB} MB)。このリングスロットの確保合計 {TotalMB} MB"
					u8"(reset では解放されない)。",
					chunkCount + 1, chunkSize / kMB, reservedBytes / kMB);
			}
			// ループ先頭へ戻り、新チャンクから CAS で確保する。
		}
	}

	void TransientAllocatorD3D12::Reset()
	{
		// フレーム境界(単一スレッド)。記録ジョブは全て join 済みが前提。
		const uint32_t chunkCount{ _chunkCount.load(std::memory_order::relaxed) };
		uint64_t usedBytes{ 0 };
		for (uint32_t chunkIndex{ 0 }; chunkIndex < chunkCount; ++chunkIndex)
		{
			usedBytes += _chunks[chunkIndex]->offset.load(std::memory_order::relaxed);
			_chunks[chunkIndex]->offset.store(0, std::memory_order::relaxed);
		}
		_highWaterBytes = (std::max)(_highWaterBytes, usedBytes);
	}

	TransientAllocatorD3D12::Stats TransientAllocatorD3D12::GetStats() const
	{
		Stats stats{};
		stats.chunkCount = _chunkCount.load(std::memory_order::relaxed);
		for (uint32_t chunkIndex{ 0 }; chunkIndex < stats.chunkCount; ++chunkIndex)
		{
			stats.reservedBytes += _chunks[chunkIndex]->size;
		}
		stats.highWaterBytes = _highWaterBytes;
		return stats;
	}

	void TransientAllocatorD3D12::ReleaseAll()
	{
		const uint32_t chunkCount{ _chunkCount.load(std::memory_order::relaxed) };
		for (uint32_t chunkIndex{ 0 }; chunkIndex < chunkCount; ++chunkIndex)
		{
			_chunks[chunkIndex].reset();
		}
		_chunkCount.store(0, std::memory_order::relaxed);
	}

	//----------------------------------------------------------------------
	// DeviceD3D12: 生成・初期化
	//----------------------------------------------------------------------

	DeviceD3D12::DeviceD3D12(TRefCountPtr<IDXGIFactory6> factory, TRefCountPtr<IDXGIAdapter3> adapter)
		: _factory{ std::move(factory) }
		, _adapter{ std::move(adapter) }
	{
		if (_adapter != nullptr)
		{
			_adapterInfo = QueryAdapterInfo(*_adapter.Get());
		}
	}

	DeviceD3D12::~DeviceD3D12()
	{
		if (!_device)
		{
			return;
		}
		WaitIdle();
		WriteBackPipelineLibrary(); // PSO スロットの破棄より前(created が ID3D12PipelineState を持っている間)

#if ZEN_GPU_PROFILER_TRACY
		// GPUアイドル後に破棄(コンテキストのdtorが残タイムスタンプの完了待ち+回収を行うため、
		// device/queueが生存しているこの時点で行う)。
		if (_gpuProfilingContext)
		{
			tracy::DestroyD3D12Context(_gpuProfilingContext);
			_gpuProfilingContext = nullptr;
		}
#endif

		ProcessDeferredReleases();
		for (TransientAllocatorD3D12& allocator : _transientAllocators)
		{
			allocator.ReleaseAll();
		}

		if (_budgetChangeEvent != nullptr)
		{
			_adapter->UnregisterVideoMemoryBudgetChangeNotification(_budgetChangeCookie);
			::CloseHandle(_budgetChangeEvent);
			_budgetChangeEvent = nullptr;
		}
	}

	void DeviceD3D12::AssertResourceOwnerThread() const
	{
		// 契約(クラスコメント): Create/Destroy/view 遅延生成は単一スレッドのみ。並列記録スレッドから
		// 混入すると THandlePool の再配置で他スレッドの slot 参照が死ぬ(間欠クラッシュ)。
		const uint32_t owner{ _resourceOwnerThreadId.load(std::memory_order_relaxed) };
		ZEN_ASSERT_MSG(owner == 0 || ::GetCurrentThreadId() == owner,
			u8"リソース生成/破棄/ビュー遅延生成がオーナースレッド以外から呼ばれた(スレッディング契約違反)");
	}

	void DeviceD3D12::TransferResourceOwnerToCurrentThread() noexcept
	{
		_resourceOwnerThreadId.store(::GetCurrentThreadId(), std::memory_order_relaxed);
	}

	// PipelineLibrary の補助(実装本体はファイル後半「PipelineLibrary」節)。
	namespace
	{
		PipelineLibraryStore* g_defaultPipelineLibraryStore{ nullptr };

		/** bytes から ID3D12PipelineLibrary1 を作る。bytes は呼び手がライブラリの寿命中保持すること(D3D12 の契約)。 */
		[[nodiscard]] HRESULT CreatePipelineLibraryFrom(ID3D12Device1& device, const Span<const std::byte> bytes,
			TRefCountPtr<ID3D12PipelineLibrary1>& outLibrary)
		{
			outLibrary = nullptr;
			return device.CreatePipelineLibrary(bytes.empty() ? nullptr : bytes.data(), bytes.size(), IID_PPV_ARGS(outLibrary.GetInitAddress()));
		}

		[[nodiscard]] const char8_t* DescribePipelineLibraryError(const HRESULT hr) noexcept
		{
			switch (hr)
			{
			case D3D12_ERROR_ADAPTER_NOT_FOUND: return u8"別の GPU で作られたデータ";
			case D3D12_ERROR_DRIVER_VERSION_MISMATCH: return u8"別のドライバで作られたデータ";
			case E_INVALIDARG: return u8"壊れたデータ";
			case DXGI_ERROR_UNSUPPORTED: return u8"非対応";
			default: return u8"不明な失敗";
			}
		}

		[[nodiscard]] bool SerializePipelineLibrary(ID3D12PipelineLibrary1& library, TArray<std::byte>& outBytes)
		{
			const SIZE_T size{ library.GetSerializedSize() };
			outBytes.Resize(static_cast<TArray<std::byte>::SizeType>(size));
			return size == 0 || SUCCEEDED(library.Serialize(outBytes.GetData(), size));
		}

		void CopyBytes(const Span<const std::byte> source, TArray<std::byte>& out)
		{
			out.Resize(static_cast<TArray<std::byte>::SizeType>(source.size()));
			if (!source.empty())
			{
				std::memcpy(out.GetData(), source.data(), source.size());
			}
		}
	}


	ResultCode DeviceD3D12::Init(const DeviceDesc& desc, ID3D12DeviceFactory* deviceFactory)
	{
		_resourceOwnerThreadId = ::GetCurrentThreadId();
		_gpuProfilerBackend = desc.gpuProfilerBackend;

		TRefCountPtr<ID3D12Device> device{};
		HRESULT createResult{ E_FAIL };
		if (deviceFactory != nullptr)
		{
			createResult = deviceFactory->CreateDevice(_adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(device.GetInitAddress()));
			if (createResult == DXGI_ERROR_UNSUPPORTED)
			{
				// ドライバが独立デバイス(シングルトンにしないデバイス)に非対応。ファクトリの検証設定をプロセス全体へ写して
				// 従来の生成に戻す(デバイスは作れるが、設定は後から作るデバイスにも残る)。
				ZEN_LOG(LogRhiDevice, Warning,
					u8"ドライバが独立デバイスに非対応。検証設定をプロセス全体に掛けて生成する(後から作る検証なしのデバイスにも残る)");
				deviceFactory->ApplyToGlobalState();
				deviceFactory = nullptr;
			}
			else if (createResult == DXGI_ERROR_ALREADY_EXISTS)
			{
				// 独立デバイス非対応のドライバで、同じアダプタのシングルトンが生存中(上の経路か PIX 選択時に作ったもの)。
				// 従来どおりそのシングルトンを共有する。設定はプロセス全体のまま変えない(生存中のシングルトンの設定を
				// 変えると device removed になる)ので、このデバイスの検証レベルは既存のものに従う。
				ZEN_LOG(LogRhiDevice, Warning,
					u8"同じアダプタのデバイスが生存中で、ドライバが独立デバイスに非対応。既存のデバイスを共有する(検証レベルは既存のものに従う)");
				deviceFactory = nullptr;
			}
		}
		if (deviceFactory == nullptr)
		{
			createResult = ::D3D12CreateDevice(_adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(device.GetInitAddress()));
		}
		if (FAILED(createResult))
		{
			return ResultCode::Failure;
		}

		if (!MeetsFeatureFloor(device.Get()))
		{
			return ResultCode::UnsupportedHardware;
		}

		if (FAILED(device->QueryInterface(IID_PPV_ARGS(_device.GetInitAddress()))))
		{
			return ResultCode::Failure;
		}

		// GPU メモリアロケータ(D3D12MA)。旧 committed 経路(バッファ/テクスチャ/加速構造/readback/トランジェント)は
		// すべてこれを通す。CreateHeap + Placed(RenderGraph のエイリアシング)は従来どおり生の ID3D12Heap。
		//   - DEFAULT_POOLS_NOT_ZEROED: 既定プールのヒープを CREATE_NOT_ZEROED で作る(生成コスト削減。
		//     中身は discard/clear/upload してから使う契約なので問題ない)。
		//   - MSAA_TEXTURES_ALWAYS_COMMITTED: MSAA は 4MB 整列が必要なので専用ヒープにし、既定プール(64KB 整列)の
		//     断片化を避ける。
		{
			D3D12MA::ALLOCATOR_DESC allocatorDesc{};
			allocatorDesc.Flags = static_cast<D3D12MA::ALLOCATOR_FLAGS>(
				D3D12MA::ALLOCATOR_FLAG_DEFAULT_POOLS_NOT_ZEROED | D3D12MA::ALLOCATOR_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED);
			allocatorDesc.pDevice = _device.Get();
			allocatorDesc.PreferredBlockSize = 0; // 既定(64MB)
			// D3D12MA の CPU 側メタデータ(ブロック/アロケーション管理構造)を Zen の Memory::Allocate(Tag::Rhi)へ向ける。
			// アロケータより長生きする必要があるので静的記憶域に置く。
			static const D3D12MA::ALLOCATION_CALLBACKS allocationCallbacks
			{
				.pAllocate = [](size_t size, size_t alignment, void*) -> void* { return Memory::Allocate(size, alignment, Memory::Tag::Rhi); },
				.pFree = [](void* pointer, void*) { Memory::Deallocate(pointer); },
				.pPrivateData = nullptr
			};
			allocatorDesc.pAllocationCallbacks = &allocationCallbacks;
			allocatorDesc.pAdapter = _adapter.Get(); // Budget(QueryVideoMemoryInfo)用
			if (FAILED(D3D12MA::CreateAllocator(&allocatorDesc, _allocator.GetInitAddress())))
			{
				return ResultCode::Failure;
			}

			// GPU が毎フレーム書く RT/DSV/UAV テクスチャのプール。既定プールと同じ置き方(DEFAULT・Tier2 で全種類混在・
			// 非ゼロ初期化・MSAA は専用ヒープ)で、常駐優先度だけ High にする。既定プールのヒープは用途フラグが無いので
			// OS からは中身が見えず Normal 扱い = VRAM 不足時に読み取り専用のテクスチャと同列に退避される。
			D3D12MA::POOL_DESC poolDesc{};
			poolDesc.Flags = D3D12MA::POOL_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED;
			poolDesc.HeapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
			poolDesc.HeapFlags = D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
			poolDesc.BlockSize = 0; // 既定(64MB)
			poolDesc.ResidencyPriority = D3D12_RESIDENCY_PRIORITY_HIGH;
			if (FAILED(_allocator->CreatePool(&poolDesc, _gpuWrittenTexturePool.GetInitAddress())))
			{
				return ResultCode::Failure;
			}
			_gpuWrittenTexturePool->SetName(L"GpuWrittenTextures");
		}

		// OS の予算変更通知(他アプリの VRAM 使用・フォアグラウンド切り替えで予算が変わる)。
		// 失敗しても致命ではない(D3D12MA の周期照会で追従する)。
		_budgetChangeEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (_budgetChangeEvent != nullptr
			&& FAILED(_adapter->RegisterVideoMemoryBudgetChangeNotificationEvent(_budgetChangeEvent, &_budgetChangeCookie)))
		{
			::CloseHandle(_budgetChangeEvent);
			_budgetChangeEvent = nullptr;
		}

		// DXR Tier 1.1(インライン RayQuery)。機能フロアには含めない(非対応 GPU でもレイトレ以外は動く)。
		{
			D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
			_supportsRayTracing = SUCCEEDED(_device->CheckFeatureSupport(
				D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5)))
				&& options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1;
		}

		// Sampler Feedback(MinMip)。機能フロアには含めない(テスト・診断・将来のストリーミングのフィードバック用)。
		{
			D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
			_supportsSamplerFeedback = SUCCEEDED(_device->CheckFeatureSupport(
				D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7)))
				&& options7.SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9;
		}

		// SM6.6 の 64bit 整数アトミック(VisBuffer の SW ラスタが InterlockedMax64 を使う前提機能)。
		// 機能フロアには含めない(非対応 GPU は HW ラスタ経路のみ)。bindless 一本化のため、
		// descriptor heap 経由アクセスの保証(OPTIONS11)まで揃って初めて対応と判定する。
		{
			D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1{};
			D3D12_FEATURE_DATA_D3D12_OPTIONS9 options9{};
			D3D12_FEATURE_DATA_D3D12_OPTIONS11 options11{};
			_supportsInt64Atomics =
				SUCCEEDED(_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1)))
				&& options1.Int64ShaderOps
				&& SUCCEEDED(_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS9, &options9, sizeof(options9)))
				&& options9.AtomicInt64OnTypedResourceSupported
				&& options9.AtomicInt64OnGroupSharedSupported
				&& SUCCEEDED(_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS11, &options11, sizeof(options11)))
				&& options11.AtomicInt64OnDescriptorHeapResourceSupported;
		}

		if (desc.validationLevel != ValidationLevel::Disabled)
		{
			EnableBreakOnD3D12Error(_device.Get());
		}

		for (uint8_t i{ 0 }; i < NumQueues; ++i)
		{
			_queues[i] = std::make_unique<CommandQueueD3D12>(*this, static_cast<CommandQueueType>(i));
			if (const ResultCode result{ _queues[i]->Init() }; result != ResultCode::Success)
			{
				return result;
			}
		}

		if (!_bindlessResources.Init(_device.Get()) || !_bindlessSamplers.Init(_device.Get()))
		{
			return ResultCode::Failure;
		}
		// 既知の固定番号(WellKnownSrv)を先頭に予約し、結ばれるまでは null の raw SRV(読み出し 0)を置く。
		_bindlessResources.ReserveLeadingIndices(WellKnownSrvSlotCount);
		for (uint32_t slot{ 0 }; slot < WellKnownSrvSlotCount; ++slot)
		{
			BindWellKnownBufferSrv(static_cast<WellKnownSrv>(slot), BufferHandle{});
		}
		_rtvAllocator.Init(_device.Get());
		_dsvAllocator.Init(_device.Get());

		if (const ResultCode result{ CreateGlobalRootSignature(desc.rootSignature) }; result != ResultCode::Success)
		{
			return result;
		}
		InitPipelineLibrary(desc); // ルートシグネチャの後(シリアライズ結果を名前に混ぜる)・最初の PSO 生成より前
		if (const ResultCode result{ CreateIndirectSignatures() }; result != ResultCode::Success)
		{
			return result;
		}

		// GPUタイムスタンプ用のクエリヒープとReadbackバッファ(フレームリングで分割使用)。
		{
			constexpr uint32_t totalTimestamps{ MaxFramesInFlight * MaxTimestampsPerFrame };

			const D3D12_QUERY_HEAP_DESC queryHeapDesc
			{
				.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP,
				.Count = totalTimestamps,
				.NodeMask = 0
			};
			if (FAILED(_device->CreateQueryHeap(&queryHeapDesc, IID_PPV_ARGS(_timestampQueryHeap.GetInitAddress()))))
			{
				return ResultCode::Failure;
			}

			const D3D12_RESOURCE_DESC1 readbackDesc
			{
				.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
				.Alignment = 0,
				.Width = totalTimestamps * sizeof(uint64_t),
				.Height = 1,
				.DepthOrArraySize = 1,
				.MipLevels = 1,
				.Format = DXGI_FORMAT_UNKNOWN,
				.SampleDesc = {.Count = 1, .Quality = 0 },
				.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
				.Flags = D3D12_RESOURCE_FLAG_NONE,
				.SamplerFeedbackMipRegion = {}
			};
			// バッファにレイアウトはない。他のバッファ生成と同じく D3D12MA(Enhanced Barriers 版)で作る。
			if (FAILED(AllocateResource(
				*_allocator.Get(),
				D3D12_HEAP_TYPE_READBACK,
				readbackDesc,
				D3D12_BARRIER_LAYOUT_UNDEFINED,
				nullptr,
				u8"TimestampReadback",
				_timestampReadbackAllocation,
				_timestampReadback)))
			{
				return ResultCode::Failure;
			}

			void* mapped{ nullptr };
			_timestampReadback->Map(0, nullptr, &mapped);
			_timestampReadbackData = static_cast<const uint64_t*>(mapped);

			// キューごとのタイムスタンプ周波数(Copyキューは計測対象外)。
			_queues[static_cast<uint8_t>(CommandQueueType::Graphics)]->GetD3D12CommandQueue()->GetTimestampFrequency(&_timestampFrequencies[static_cast<uint8_t>(CommandQueueType::Graphics)]);
			_queues[static_cast<uint8_t>(CommandQueueType::Compute)]->GetD3D12CommandQueue()->GetTimestampFrequency(&_timestampFrequencies[static_cast<uint8_t>(CommandQueueType::Compute)]);
		}

#if ZEN_GPU_PROFILER_TRACY
		// Tracyバックエンド選択時のみ、GraphicsキューのGPUプロファイリングコンテキストを生成する。
		// 自前のクエリヒープ/Readback/フェンスを持つため、既存のタイムスタンプ系とは独立。
		if (_gpuProfilerBackend == GpuProfilerBackend::Tracy)
		{
			ID3D12CommandQueue* const graphicsQueue{
				_queues[static_cast<uint8_t>(CommandQueueType::Graphics)]->GetD3D12CommandQueue() };
			_gpuProfilingContext = tracy::CreateD3D12Context(_device.Get(), graphicsQueue);
			if (_gpuProfilingContext)
			{
				static constexpr char kName[]{ "Graphics" };
				_gpuProfilingContext->Name(kName, sizeof(kName) - 1);
			}
		}
#endif

		return ResultCode::Success;
	}

	ResultCode DeviceD3D12::CreateGlobalRootSignature(const GlobalRootSignatureDesc& desc)
	{
		// グローバルルートシグネチャ。全PSO共通でこれ1つしか存在しない。
		// レイアウトは固定形(構成値はレンダラが注入。正典=ZnRenderCore/ShaderConstantSlot.h):
		// [0]    ルート定数 × pushConstantDwords (b0) : per-draw/dispatch 専用
		// [1..N] ルートCBV × rootCbvCount (b1..bN)  : SetRootConstantBuffer(slot)
		// SRV/UAVはResourceDescriptorHeapで直接インデックスするため、ディスクリプタテーブルは存在しない。
		ZEN_EXPECTS(desc.pushConstantDwords > 0);
		ZEN_EXPECTS(desc.pushConstantDwords + desc.rootCbvCount * 2 <= MaxRootSignatureDwords);

		std::vector<D3D12_ROOT_PARAMETER1> rootParams{};
		rootParams.reserve(1 + desc.rootCbvCount);
		rootParams.push_back(D3D12_ROOT_PARAMETER1
		{
			.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
			.Constants = {.ShaderRegister = 0, .RegisterSpace = 0, .Num32BitValues = desc.pushConstantDwords },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL
		});
		for (uint32_t i{ 0 }; i < desc.rootCbvCount; ++i)
		{
			rootParams.push_back(D3D12_ROOT_PARAMETER1
			{
				.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
				.Descriptor = {.ShaderRegister = 1 + i, .RegisterSpace = 0, .Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE },
				.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL
			});
		}

		std::vector<D3D12_STATIC_SAMPLER_DESC> staticSamplers{};
		staticSamplers.reserve(desc.staticSamplers.size());
		for (const StaticSamplerDesc& sampler : desc.staticSamplers)
		{
			staticSamplers.push_back(MakeStaticSampler(sampler));
		}

		const D3D12_VERSIONED_ROOT_SIGNATURE_DESC versionedDesc
		{
			.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
			.Desc_1_1 =
			{
				.NumParameters = static_cast<UINT>(rootParams.size()),
				.pParameters = rootParams.data(),
				.NumStaticSamplers = static_cast<UINT>(staticSamplers.size()),
				.pStaticSamplers = staticSamplers.data(),
				.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED
					| D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED
			}
		};

		TRefCountPtr<ID3DBlob> blob{};
		TRefCountPtr<ID3DBlob> errorBlob{};
		if (FAILED(D3D12SerializeVersionedRootSignature(&versionedDesc, blob.GetInitAddress(), errorBlob.GetInitAddress())))
		{
			return ResultCode::Failure;
		}

		CopyBytes(Span<const std::byte>{ static_cast<const std::byte*>(blob->GetBufferPointer()), blob->GetBufferSize() }, _globalRootSignatureBlob);
		if (FAILED(_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(_globalRootSignature.GetInitAddress()))))
		{
			return ResultCode::Failure;
		}
		d3d12::SetDebugObjectName(_globalRootSignature.Get(), u8"GlobalRootSignature");

		// CommandContextの実行時検証用に構成値を保持する。
		_pushConstantDwords = desc.pushConstantDwords;
		_rootCbvCount = desc.rootCbvCount;

		return ResultCode::Success;
	}

	ResultCode DeviceD3D12::CreateIndirectSignatures()
	{
		const auto createSignature = [this](D3D12_INDIRECT_ARGUMENT_TYPE argType, uint32_t stride, ID3D12CommandSignature** outSignature) -> bool
		{
			const D3D12_INDIRECT_ARGUMENT_DESC argDesc{ .Type = argType };
			const D3D12_COMMAND_SIGNATURE_DESC desc
			{
				.ByteStride = stride,
				.NumArgumentDescs = 1,
				.pArgumentDescs = &argDesc,
				.NodeMask = 0
			};
			// 引数がDraw/Dispatchのみのシグネチャはルートシグネチャ不要。
			return SUCCEEDED(_device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(outSignature)));
		};

		if (!createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(D3D12_DRAW_ARGUMENTS), _drawIndirectSignature.GetInitAddress())
			|| !createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), _drawIndexedIndirectSignature.GetInitAddress())
			|| !createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(D3D12_DISPATCH_ARGUMENTS), _dispatchIndirectSignature.GetInitAddress())
			// メッシュシェーダは機能フロア(MeetsFeatureFloor)なので、このシグネチャは常に作れる。
			|| !createSignature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, sizeof(D3D12_DISPATCH_MESH_ARGUMENTS), _dispatchMeshIndirectSignature.GetInitAddress()))
		{
			return ResultCode::Failure;
		}

		return ResultCode::Success;
	}

	//----------------------------------------------------------------------
	// フレームライフサイクル
	//----------------------------------------------------------------------

	void DeviceD3D12::BeginFrame()
	{
		CheckDeviceRemoved();

		++_frameCount;
		_frameRingIndex = static_cast<uint32_t>(_frameCount % MaxFramesInFlight);

		// MaxFramesInFlightフレーム前のGPU完了を待つ(リングのリソースを再利用するため)。
		for (uint8_t i{ 0 }; i < NumQueues; ++i)
		{
			const uint64_t fenceValue{ _frameEndFenceValues[_frameRingIndex][i] };
			if (fenceValue != 0)
			{
				_queues[i]->WaitForFenceValueOnCpu(fenceValue);
			}
			_queues[i]->ProcessSubmissions();
		}

		_transientAllocators[_frameRingIndex].Reset();

		// このリングスロットに残っているタイムスタンプはMaxFramesInFlight前のフレームのもので、
		// 上のフェンス待機により読み取り可能になっている。スロットを再利用する前に件数を退避する
		// (満杯フレームはカウンタが容量を超えている=実在する範囲へクランプ。ResolveTimestamps と同じ)。
		_completedTimestampCount = (std::min)(
			_timestampCounts[_frameRingIndex].load(std::memory_order::relaxed), MaxTimestampsPerFrame);
		_timestampCounts[_frameRingIndex].store(0, std::memory_order::relaxed);

		ProcessDeferredReleases();

		// D3D12MA にフレーム番号を通知する(Budget の QueryVideoMemoryInfo 再取得はこれを契機に間引かれる)。
		_allocator->SetCurrentFrameIndex(static_cast<UINT>(_frameCount));
		CheckVideoMemoryBudget();
	}

	bool DeviceD3D12::QueryLocalVideoMemory(uint64_t& outBudgetBytes, uint64_t& outUsageBytes) const
	{
		if (_allocator)
		{
			// D3D12MA の Budget は IDXGIAdapter3::QueryVideoMemoryInfo(LOCAL)をキャッシュしたもの
			// (UMA では非ローカルも同じセグメントに畳まれる)。
			D3D12MA::Budget localBudget{};
			_allocator->GetBudget(&localBudget, nullptr);
			if (localBudget.BudgetBytes != 0)
			{
				outBudgetBytes = localBudget.BudgetBytes;
				outUsageBytes = localBudget.UsageBytes;
				return true;
			}
		}

		// アロケータ生成前/Budget 未取得時のフォールバック。
		DXGI_QUERY_VIDEO_MEMORY_INFO info{};
		if (_adapter == nullptr
			|| FAILED(_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
		{
			return false;
		}
		outBudgetBytes = info.Budget;
		outUsageBytes = info.CurrentUsage;
		return true;
	}

	void DeviceD3D12::CheckVideoMemoryBudget()
	{
		uint64_t budget{ 0 };
		uint64_t usage{ 0 };
		bool known{ false };

		// OS の予算変更通知が来ていれば DXGI を直接照会する(D3D12MA のキャッシュは周期更新なので数フレーム遅れうる)。
		if (_budgetChangeEvent != nullptr && ::WaitForSingleObject(_budgetChangeEvent, 0) == WAIT_OBJECT_0)
		{
			DXGI_QUERY_VIDEO_MEMORY_INFO info{};
			if (SUCCEEDED(_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget != 0)
			{
				constexpr uint64_t kMB{ 1024ull * 1024ull };
				if (_videoMemoryStatus.budgetBytes != 0 && info.Budget != _videoMemoryStatus.budgetBytes)
				{
					ZEN_LOG(LogRhiMemory, Info, u8"ビデオメモリ予算が変わりました: {Old} MB → {New} MB(使用 {Used} MB)",
						_videoMemoryStatus.budgetBytes / kMB, info.Budget / kMB, info.CurrentUsage / kMB);
				}
				budget = info.Budget;
				usage = info.CurrentUsage;
				known = true;
			}
			++_videoMemoryStatus.budgetChangeCount;
		}
		if (!known && (!QueryLocalVideoMemory(budget, usage) || budget == 0))
		{
			return;
		}
		_videoMemoryStatus.budgetBytes = budget;
		_videoMemoryStatus.usageBytes = usage;

		const bool overBudget{ usage > budget };
		// 超過へ遷移した瞬間と、超過継続中は約 120 フレームごとに警告する(毎フレームのスパムを避ける)。
		if (overBudget)
		{
			if (!_videoMemoryOverBudget || (_frameCount - _lastVideoMemoryWarnFrame) >= 120)
			{
				constexpr uint64_t kMB{ 1024ull * 1024ull };
				ZEN_LOG(LogRhiMemory, Warning,
					u8"ビデオメモリが予算を超過しています: 使用 {Used} MB / 予算 {Budget} MB ({Over} MB 超過)。"
					u8"GPU リソースがシステムメモリへ退避され描画が著しく低速化します"
					u8"(レンダー解像度/作業セットを下げるか、他アプリの VRAM を解放してください)。",
					usage / kMB, budget / kMB, (usage - budget) / kMB);
				// 何が食っているかの内訳(ヒープタイプ別)を併記する。
				LogVideoMemoryStatistics();
				_lastVideoMemoryWarnFrame = _frameCount;
			}
		}
		else if (_videoMemoryOverBudget)
		{
			ZEN_LOG(LogRhiMemory, Info, u8"ビデオメモリが予算内に復帰しました。");
		}
		_videoMemoryOverBudget = overBudget;
	}

	void DeviceD3D12::WarnIfAllocationExceedsBudget(const uint64_t sizeInBytes, const char8_t* debugName, const bool countedInUsage)
	{
		if (sizeInBytes < LargeAllocationWarnBytes)
		{
			return;
		}
		uint64_t budget{ 0 };
		uint64_t usage{ 0 };
		if (!QueryLocalVideoMemory(budget, usage) || budget == 0)
		{
			return;
		}
		// D3D12MA の使用量は「最後の DXGI 照会値 + それ以降に D3D12MA が確保したブロック」なので、
		// D3D12MA 経由の確保は既に含まれている。生ヒープはこれから作るので足して見積もる。
		const uint64_t usageAfter{ countedInUsage ? usage : usage + sizeInBytes };
		if (usageAfter <= budget)
		{
			return;
		}
		constexpr uint64_t kMB{ 1024ull * 1024ull };
		ZEN_LOG(LogRhiMemory, Warning,
			u8"大きい GPU メモリ確保でビデオメモリ予算を超えます: '{Name}' {Size} MB → 使用 {Used} MB / 予算 {Budget} MB。"
			u8"OS が VRAM 内に置き場所を探せず退避(PCIe 越しのアクセス)になりうる",
			debugName != nullptr ? debugName : u8"(無名)", sizeInBytes / kMB, usageAfter / kMB, budget / kMB);
	}

	namespace
	{
		/**
		* テクスチャの最も細かい mip を dropCount 段省いた desc(省けなければ false)。
		* 2D の配列数と cube の面数は保つ。3D は奥行きも半分にする。ブロック圧縮は最上位寸法をブロックの倍数へ切り上げる
		* (D3D12 の要件。実際に mip を省いて作るときも同じ丸めになる)。
		*/
		[[nodiscard]] bool MakeDroppedMipDesc(const TextureDesc& desc, const uint32_t dropCount, TextureDesc& outDesc)
		{
			if (desc.numMipLevels <= dropCount)
			{
				return false;
			}
			outDesc = desc;
			const TextureFormatInfo& info{ GetTextureFormatInfo(desc.format) };
			const auto shrink = [dropCount](const uint32_t extent, const uint32_t block)
				{
					const uint32_t reduced{ (std::max)(1u, extent >> dropCount) };
					return (reduced + block - 1) / block * block;
				};
			outDesc.width = shrink(desc.width, info.blockWidth);
			outDesc.height = shrink(desc.height, info.blockHeight);
			if (desc.dimension == TextureDimension::Texture3D)
			{
				outDesc.depthOrArraySize = static_cast<uint16_t>((std::max)(1u, static_cast<uint32_t>(desc.depthOrArraySize) >> dropCount));
			}
			outDesc.numMipLevels = static_cast<uint8_t>(desc.numMipLevels - dropCount);
			return true;
		}
	}

	VideoMemoryBreakdown DeviceD3D12::CollectVideoMemoryBreakdown(const uint32_t topTextureCount) const
	{
		VideoMemoryBreakdown result{};
		result.status = _videoMemoryStatus;
		// 診断はいつ呼ばれてもよいので、予算/使用量はその場で取り直す(BeginFrame 前でも値が出る)。
		(void)QueryLocalVideoMemory(result.status.budgetBytes, result.status.usageBytes);
		const auto add = [&result](const VideoMemoryCategory category, const D3D12MA::Allocation* allocation)
			{
				VideoMemoryCategoryStats& stats{ result.categories[static_cast<size_t>(category)] };
				stats.allocatedBytes += allocation->GetSize();
				++stats.count;
			};

		// 理論削減量: 配置要件(GetResourceAllocationInfo2)で測った「元の desc − mip を省いた desc」。
		// 実割当は 64KB 粒度などで丸まるので、同じ物差し同士の差を取る。
		const auto saving = [this](const TextureDesc& desc, const uint32_t dropCount) -> uint64_t
			{
				TextureDesc dropped{};
				if (!MakeDroppedMipDesc(desc, dropCount, dropped))
				{
					return 0;
				}
				const uint64_t full{ GetTextureMemoryRequirements(desc).sizeInBytes };
				const uint64_t reduced{ GetTextureMemoryRequirements(dropped).sizeInBytes };
				return (reduced == UINT64_MAX || reduced >= full) ? 0 : full - reduced;
			};

		std::vector<VideoMemoryTextureEntry> textures{};
		_textures.ForEachSlot([&](const TextureSlotD3D12& slot)
			{
				if (slot.resource == nullptr)
				{
					return; // 解放済みスロット
				}
				if (slot.reserved)
				{
					// 予約テクスチャ: 割当量 = マップ中のタイル。理論削減量は出さない(既に mip 単位で出し入れしている)。
					VideoMemoryCategoryStats& stats{ result.categories[static_cast<size_t>(VideoMemoryCategory::ReadOnlyTexture)] };
					stats.allocatedBytes += static_cast<uint64_t>(slot.mappedTileCount) * ReservedTileSizeInBytes;
					++stats.count;
					++result.heaps.reservedTextureCount;
					return;
				}
				if (slot.allocation == nullptr)
				{
					// エイリアス用ヒープ上の Placed(ヒープ量で数える)か、D3D12MA 外(スワップチェーン等)。割当量には数えない。
					++(slot.placedOnAliasingHeap ? result.heaps.placedTextureCount : result.heaps.externalTextureCount);
					return;
				}
				const VideoMemoryCategory category{ IsGpuWrittenTextureUsage(slot.desc.usage)
					? VideoMemoryCategory::GpuWrittenTexture : VideoMemoryCategory::ReadOnlyTexture };
				add(category, slot.allocation.Get());

				VideoMemoryTextureEntry entry{};
				entry.category = category;
				entry.width = slot.desc.width;
				entry.height = slot.desc.height;
				entry.depthOrArraySize = slot.desc.depthOrArraySize;
				entry.dimension = slot.desc.dimension;
				entry.format = slot.desc.format;
				entry.numMipLevels = slot.desc.numMipLevels;
				entry.allocatedBytes = slot.allocation->GetSize();
				if (category == VideoMemoryCategory::ReadOnlyTexture)
				{
					entry.savingDropOneMip = saving(slot.desc, 1);
					entry.savingDropTwoMips = saving(slot.desc, 2);
					result.readOnlyTextureSavingDropOneMip += entry.savingDropOneMip;
					result.readOnlyTextureSavingDropTwoMips += entry.savingDropTwoMips;
				}
				if (topTextureCount > 0)
				{
					if (const wchar_t* const wideName{ slot.allocation->GetName() })
					{
						const TStringCast<char8_t> utf8Name{ StrCast<char8_t>(wideName) };
						if (utf8Name.IsValid())
						{
							entry.name = String{ utf8Name.Get() };
						}
					}
					textures.push_back(std::move(entry));
				}
			});

		std::vector<VideoMemoryBufferEntry> buffers{};
		const auto addBuffer = [&](const VideoMemoryCategory category, const D3D12MA::Allocation* allocation)
			{
				add(category, allocation);
				if (topTextureCount > 0)
				{
					VideoMemoryBufferEntry entry{};
					entry.category = category;
					entry.allocatedBytes = allocation->GetSize();
					if (const wchar_t* const wideName{ allocation->GetName() })
					{
						const TStringCast<char8_t> utf8Name{ StrCast<char8_t>(wideName) };
						if (utf8Name.IsValid())
						{
							entry.name = String{ utf8Name.Get() };
						}
					}
					buffers.push_back(std::move(entry));
				}
			};

		_buffers.ForEachSlot([&](const BufferSlotD3D12& slot)
			{
				// トランジェントのチャンクはアロケータ所有(リングとして別に出す)。
				if (slot.resource == nullptr || slot.allocation == nullptr || slot.transientChunk)
				{
					return;
				}
				addBuffer(slot.desc.memory == MemoryAccess::GpuOnly ? VideoMemoryCategory::Buffer : VideoMemoryCategory::UploadReadback,
					slot.allocation.Get());
			});

		_accelStructs.ForEachSlot([&](const AccelStructSlotD3D12& slot)
			{
				if (slot.resultAllocation != nullptr)
				{
					addBuffer(VideoMemoryCategory::AccelStructResult, slot.resultAllocation.Get());
				}
				if (slot.scratchAllocation != nullptr)
				{
					addBuffer(VideoMemoryCategory::AccelStructScratch, slot.scratchAllocation.Get());
				}
			});

		// エイリアス用ヒープ(CreateHeap)。
		_heaps.ForEachSlot([&](const HeapSlotD3D12& slot)
			{
				if (slot.heap == nullptr)
				{
					return;
				}
				if (slot.tileHeap)
				{
					result.heaps.tileHeapBytes += slot.sizeInBytes;
					++result.heaps.tileHeapCount;
					return;
				}
				result.heaps.aliasingHeapBytes += slot.sizeInBytes;
				++result.heaps.aliasingHeapCount;
			});

		// ヒープ量(D3D12MA のブロック)。既定プールの値は全体 − カスタムプール。
		if (_allocator)
		{
			D3D12MA::TotalStatistics total{};
			_allocator->CalculateStatistics(&total);
			D3D12MA::DetailedStatistics pool{};
			if (_gpuWrittenTexturePool)
			{
				_gpuWrittenTexturePool->CalculateStatistics(&pool);
			}
			const D3D12MA::Statistics& defaultHeap{ total.HeapType[0].Stats }; // D3D12_HEAP_TYPE_DEFAULT
			result.heaps.gpuWrittenPoolBlockBytes = pool.Stats.BlockBytes;
			result.heaps.gpuWrittenPoolAllocatedBytes = pool.Stats.AllocationBytes;
			result.heaps.defaultPoolBlockBytes = defaultHeap.BlockBytes - (std::min)(defaultHeap.BlockBytes, pool.Stats.BlockBytes);
			result.heaps.defaultPoolAllocatedBytes = defaultHeap.AllocationBytes - (std::min)(defaultHeap.AllocationBytes, pool.Stats.AllocationBytes);
			result.heaps.uploadReadbackBlockBytes = total.HeapType[1].Stats.BlockBytes + total.HeapType[2].Stats.BlockBytes
				+ total.HeapType[4].Stats.BlockBytes; // UPLOAD + READBACK + GPU_UPLOAD
		}

		if (topTextureCount > 0)
		{
			const size_t keep{ (std::min)(textures.size(), static_cast<size_t>(topTextureCount)) };
			std::partial_sort(textures.begin(), textures.begin() + static_cast<std::ptrdiff_t>(keep), textures.end(),
				[](const VideoMemoryTextureEntry& a, const VideoMemoryTextureEntry& b) { return a.allocatedBytes > b.allocatedBytes; });
			textures.resize(keep);
			result.topTextures = std::move(textures);

			const size_t keepBuffers{ (std::min)(buffers.size(), static_cast<size_t>(topTextureCount)) };
			std::partial_sort(buffers.begin(), buffers.begin() + static_cast<std::ptrdiff_t>(keepBuffers), buffers.end(),
				[](const VideoMemoryBufferEntry& a, const VideoMemoryBufferEntry& b) { return a.allocatedBytes > b.allocatedBytes; });
			buffers.resize(keepBuffers);
			result.topBuffers = std::move(buffers);
		}
		return result;
	}

	void DeviceD3D12::LogVideoMemoryStatistics(const uint32_t topTextureCount) const
	{
		if (!_allocator)
		{
			return;
		}
		constexpr double kMB{ 1024.0 * 1024.0 };
		const auto mb = [kMB](const uint64_t bytes) { return static_cast<double>(bytes) / kMB; };
		const VideoMemoryBreakdown breakdown{ CollectVideoMemoryBreakdown(topTextureCount) };

		// OS から見た値(スワップチェーン/PSO/ディスクリプタヒープ等、下の内訳に出ない分も含む)。
		ZEN_LOG(LogRhiMemory, Info,
			u8"GPU メモリ(OS の値): 使用 {Used:.1f} MB / 予算 {Budget:.1f} MB。以下は確保量で、物理 VRAM への常駐量ではない",
			mb(breakdown.status.usageBytes), mb(breakdown.status.budgetBytes));

		ZEN_LOG(LogRhiMemory, Info, u8"  用途別の割当量(リソースごとの確保サイズ。エイリアス用ヒープ上の Placed は含まない):");
		for (size_t index{ 0 }; index < static_cast<size_t>(VideoMemoryCategory::Count); ++index)
		{
			const VideoMemoryCategoryStats& stats{ breakdown.categories[index] };
			ZEN_LOG(LogRhiMemory, Info, u8"    {Category}: {Bytes:.1f} MB({Count} 個)",
				GetVideoMemoryCategoryName(static_cast<VideoMemoryCategory>(index)), mb(stats.allocatedBytes), stats.count);
		}

		const VideoMemoryHeapStats& heaps{ breakdown.heaps };
		ZEN_LOG(LogRhiMemory, Info, u8"  ヒープ量(実際に作ったヒープ/ブロック。割当量との差はブロック内の空き):");
		ZEN_LOG(LogRhiMemory, Info, u8"    既定プール(DEFAULT): ブロック {Block:.1f} MB / 割当 {Alloc:.1f} MB",
			mb(heaps.defaultPoolBlockBytes), mb(heaps.defaultPoolAllocatedBytes));
		ZEN_LOG(LogRhiMemory, Info, u8"    RT/深度/UAV プール: ブロック {Block:.1f} MB / 割当 {Alloc:.1f} MB",
			mb(heaps.gpuWrittenPoolBlockBytes), mb(heaps.gpuWrittenPoolAllocatedBytes));
		ZEN_LOG(LogRhiMemory, Info, u8"    エイリアス用ヒープ(RenderGraph): {Bytes:.1f} MB({Count} 個。上の Placed は時分割で共有)",
			mb(heaps.aliasingHeapBytes), heaps.aliasingHeapCount);
		ZEN_LOG(LogRhiMemory, Info, u8"    タイルヒープ(予約テクスチャ {Textures} 枚): {Bytes:.1f} MB({Count} 個)",
			heaps.reservedTextureCount, mb(heaps.tileHeapBytes), heaps.tileHeapCount);
		ZEN_LOG(LogRhiMemory, Info, u8"    Upload/Readback: ブロック {Block:.1f} MB", mb(heaps.uploadReadbackBlockBytes));
		ZEN_LOG(LogRhiMemory, Info, u8"    エイリアス用ヒープ上の Placed テクスチャ: {Placed} 枚 / D3D12MA 外(スワップチェーン等): {External} 枚(どちらも割当量に数えない)",
			heaps.placedTextureCount, heaps.externalTextureCount);

		// トランジェント upload リング(Upload/Readback の主要部。reset では減らない)。
		const TransientAllocatorD3D12::Stats transientStats{ GetTransientStats() };
		ZEN_LOG(LogRhiMemory, Info,
			u8"  トランジェントリング: 確保済み {ReservedMB:.1f} MB(チャンク {Chunks} 本)、フレーム使用量の最大 {HighWaterMB:.1f} MB",
			mb(transientStats.reservedBytes), transientStats.chunkCount, mb(transientStats.highWaterBytes));

		ZEN_LOG(LogRhiMemory, Info,
			u8"  読み取り専用テクスチャの最も細かい mip を省いた場合の理論削減量: 1 段 {One:.1f} MB / 2 段 {Two:.1f} MB"
			u8"(サイズ上の上限。画質上省けるかは要求 mip の集計で判断する)",
			mb(breakdown.readOnlyTextureSavingDropOneMip), mb(breakdown.readOnlyTextureSavingDropTwoMips));

		if (!breakdown.topTextures.empty())
		{
			ZEN_LOG(LogRhiMemory, Info, u8"  割当量の大きいテクスチャ 上位 {Count} 件:", breakdown.topTextures.size());
			for (const VideoMemoryTextureEntry& entry : breakdown.topTextures)
			{
				ZEN_LOG(LogRhiMemory, Info,
					u8"    {Bytes:.2f} MB  {Name}  {Width}x{Height}x{Depth} {Format} mip {Mips}  [{Category}]  -1段 {One:.2f} MB / -2段 {Two:.2f} MB",
					mb(entry.allocatedBytes), entry.name.empty() ? String{ u8"(無名)" } : entry.name,
					entry.width, entry.height, entry.depthOrArraySize, GetTextureFormatName(entry.format), entry.numMipLevels,
					GetVideoMemoryCategoryName(entry.category), mb(entry.savingDropOneMip), mb(entry.savingDropTwoMips));
			}
		}
		if (!breakdown.topBuffers.empty())
		{
			ZEN_LOG(LogRhiMemory, Info, u8"  割当量の大きいバッファ・加速構造 上位 {Count} 件:", breakdown.topBuffers.size());
			for (const VideoMemoryBufferEntry& entry : breakdown.topBuffers)
			{
				ZEN_LOG(LogRhiMemory, Info, u8"    {Bytes:.2f} MB  {Name}  [{Category}]",
					mb(entry.allocatedBytes), entry.name.empty() ? String{ u8"(無名)" } : entry.name,
					GetVideoMemoryCategoryName(entry.category));
			}
		}
	}

	void DeviceD3D12::EndFrame()
	{
		// 提出漏れの検出: 取得したコンテキストは全て Submit で返却されているはず(残っていればアロケータが
		// 返らず、フェンスに紐付かない記録が漂う)。NoGraphicsAPI の「begin したバッファは次の submit で必ず消費」と同じ契約。
		for (uint8_t i{ 0 }; i < NumQueues; ++i)
		{
			ZEN_ASSERT_MSG(_openContextCount[i] == 0,
				u8"EndFrame 時点で未提出のコマンドコンテキストが {Count} 本残っています(queue={Queue})",
				_openContextCount[i], static_cast<uint32_t>(i));
		}
		for (uint8_t i{ 0 }; i < NumQueues; ++i)
		{
			_frameEndFenceValues[_frameRingIndex][i] = _queues[i]->Signal();
		}

#if ZEN_GPU_PROFILER_TRACY
		// このフレームのGPU作業は全Submit済み。NewFrameでGraphicsキューにSignalを打ち(=ペイロード境界)、
		// Collectで完了済みフレームのタイムスタンプを回収してTracyへ送る。
		if (_gpuProfilingContext)
		{
			_gpuProfilingContext->NewFrame();
			_gpuProfilingContext->Collect();
		}
#endif
	}

	TransientAllocation DeviceD3D12::AllocateTransient(uint64_t sizeInBytes, uint64_t alignment)
	{
		return _transientAllocators[_frameRingIndex].Allocate(*this, sizeInBytes, alignment);
	}

	TransientAllocatorD3D12::Stats DeviceD3D12::GetTransientStats() const
	{
		TransientAllocatorD3D12::Stats total{};
		for (const TransientAllocatorD3D12& allocator : _transientAllocators)
		{
			const TransientAllocatorD3D12::Stats stats{ allocator.GetStats() };
			total.reservedBytes += stats.reservedBytes;
			total.chunkCount += stats.chunkCount;
			total.highWaterBytes = (std::max)(total.highWaterBytes, stats.highWaterBytes);
		}
		return total;
	}

	uint32_t DeviceD3D12::AllocateTimestamp()
	{
		// 並列コマンド記録中に複数スレッドから呼ばれる(パス境界のタイムスタンプ)。
		// 満杯 = 予算超過(多ビューポートでパス数が膨らんだ等)。計測をスキップするだけで
		// 描画は続行する(WriteTimestamp/ResolveTimestamps/読み手は無効 index・超過分を無視する)。
		const uint32_t index{ _timestampCounts[_frameRingIndex].fetch_add(1, std::memory_order::relaxed) };
		return index < MaxTimestampsPerFrame ? index : InvalidTimestampIndex;
	}

	void DeviceD3D12::ResolveTimestamps(CommandContextD3D12& context)
	{
		// 満杯フレームはカウンタが容量を超えている(AllocateTimestamp は無効 index を返しただけ)。
		// resolve はヒープに実在する範囲へクランプする。
		const uint32_t count{ (std::min)(
			_timestampCounts[_frameRingIndex].load(std::memory_order::relaxed), MaxTimestampsPerFrame) };
		if (count == 0)
		{
			return;
		}
		const uint32_t baseIndex{ _frameRingIndex * MaxTimestampsPerFrame };
		context.GetD3D12CommandList()->ResolveQueryData(
			_timestampQueryHeap.Get(),
			D3D12_QUERY_TYPE_TIMESTAMP,
			baseIndex,
			count,
			_timestampReadback.Get(),
			static_cast<uint64_t>(baseIndex) * sizeof(uint64_t));
	}

	zen::Span<const uint64_t> DeviceD3D12::GetCompletedTimestamps() const
	{
		return zen::Span<const uint64_t>{ _timestampReadbackData + _frameRingIndex * MaxTimestampsPerFrame, _completedTimestampCount };
	}

	//----------------------------------------------------------------------
	// テクスチャ
	//----------------------------------------------------------------------

	namespace
	{
		[[nodiscard]] D3D12_RESOURCE_DESC1 ToD3D12TextureDesc(const TextureDesc& desc)
		{
			D3D12_RESOURCE_FLAGS flags{ D3D12_RESOURCE_FLAG_NONE };
			if (EnumContainsFlags(desc.usage, TextureUsage::RenderTarget))
			{
				flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
			}
			if (EnumContainsFlags(desc.usage, TextureUsage::DepthStencil))
			{
				flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
				if (!EnumContainsFlags(desc.usage, TextureUsage::ShaderResource))
				{
					flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
				}
			}
			if (EnumContainsFlags(desc.usage, TextureUsage::UnorderedAccess))
			{
				flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
			}

			return D3D12_RESOURCE_DESC1
			{
				.Dimension = ToD3D12Dimension(desc.dimension),
				.Alignment = 0,
				.Width = desc.width,
				.Height = desc.height,
				.DepthOrArraySize = desc.depthOrArraySize,
				.MipLevels = desc.numMipLevels,
				.Format = d3d12::GetFormatMapping(desc.format).resource,
				.SampleDesc = {.Count = desc.numSamples, .Quality = 0 },
				.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
				.Flags = flags,
				.SamplerFeedbackMipRegion = {}
			};
		}

		/** RT/DS使用時の最適化クリア値を構築する。返り値がfalseならクリア値なし。 */
		[[nodiscard]] bool ToD3D12ClearValue(const TextureDesc& desc, D3D12_CLEAR_VALUE& outClearValue)
		{
			const d3d12::FormatMapping& mapping{ d3d12::GetFormatMapping(desc.format) };
			if (IsDepthFormat(desc.format) && EnumContainsFlags(desc.usage, TextureUsage::DepthStencil))
			{
				outClearValue.Format = mapping.rtvOrDsv;
				outClearValue.DepthStencil = { .Depth = desc.clearDepth, .Stencil = desc.clearStencil };
				return true;
			}
			if (EnumContainsFlags(desc.usage, TextureUsage::RenderTarget))
			{
				outClearValue.Format = d3d12::ToRtvFormat(desc.format, desc.srgb);
				std::copy(std::begin(desc.clearColor), std::end(desc.clearColor), outClearValue.Color);
				return true;
			}
			return false;
		}
	}

	TextureHandle DeviceD3D12::RegisterTexture(TRefCountPtr<ID3D12Resource>&& resource, const TextureDesc& desc)
	{
		const TextureHandle handle{ _textures.Allocate() };
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		slot.resource = std::move(resource);
		slot.desc = desc;
		CreateTextureViews(slot);
		return handle;
	}

	TextureHandle DeviceD3D12::CreateTexture(const TextureCreateDesc& desc)
	{
		AssertResourceOwnerThread();
		const D3D12_RESOURCE_DESC1 resourceDesc{ ToD3D12TextureDesc(desc) };

		D3D12_CLEAR_VALUE clearValue{};
		const D3D12_CLEAR_VALUE* clearValuePtr{ ToD3D12ClearValue(desc, clearValue) ? &clearValue : nullptr };

		// MSAA は ALLOCATOR_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED(プールは POOL_FLAG_ の同名)で D3D12MA が専用ヒープにする。
		// GPU が書くテクスチャ(RT/DSV/UAV)は常駐優先度 High のプールへ(退避されると毎フレーム PCIe 越しの読み書きになる)。
		const bool gpuWritten{ IsGpuWrittenTextureUsage(desc.usage) };
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		const char8_t* const debugName{ desc.debugName ? utf8DebugName.Get() : nullptr };
		TRefCountPtr<D3D12MA::Allocation> allocation{};
		TRefCountPtr<ID3D12Resource> resource{};
		const HRESULT hr{ AllocateResource(
			*_allocator.Get(),
			D3D12_HEAP_TYPE_DEFAULT,
			resourceDesc,
			D3D12_BARRIER_LAYOUT_UNDEFINED,
			clearValuePtr,
			debugName,
			allocation,
			resource,
			gpuWritten ? _gpuWrittenTexturePool.Get() : nullptr) };
		if (FAILED(hr))
		{
			return TextureHandle{};
		}
		WarnIfAllocationExceedsBudget(allocation->GetSize(), debugName, /*countedInUsage*/ true);

		const TextureHandle handle{ RegisterTexture(std::move(resource), desc) };
		_textures.Get(handle).allocation = std::move(allocation);
		return handle;
	}

	TextureHandle DeviceD3D12::CreateTexture(const TextureCreateDesc& desc, HeapHandle heap, uint64_t offsetInBytes)
	{
		AssertResourceOwnerThread();
		const D3D12_RESOURCE_DESC1 resourceDesc{ ToD3D12TextureDesc(desc) };

		D3D12_CLEAR_VALUE clearValue{};
		const D3D12_CLEAR_VALUE* clearValuePtr{ ToD3D12ClearValue(desc, clearValue) ? &clearValue : nullptr };

		HeapSlotD3D12& heapSlot{ _heaps.Get(heap) };

		TRefCountPtr<ID3D12Resource> resource{};
		const HRESULT hr{ _device->CreatePlacedResource2(
			heapSlot.heap.Get(),
			offsetInBytes,
			&resourceDesc,
			D3D12_BARRIER_LAYOUT_UNDEFINED,
			clearValuePtr,
			0,
			nullptr,
			IID_PPV_ARGS(resource.GetInitAddress())) };

		if (FAILED(hr))
		{
			return TextureHandle{};
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		d3d12::SetDebugObjectName(resource.Get(), desc.debugName ? utf8DebugName.Get() : nullptr);

		const TextureHandle handle{ RegisterTexture(std::move(resource), desc) };
		_textures.Get(handle).placedOnAliasingHeap = true;
		return handle;
	}

	HeapHandle DeviceD3D12::CreateHeap(uint64_t sizeInBytes, const ResidencyPriority priority, const char8_t* debugName)
	{
		WarnIfAllocationExceedsBudget(sizeInBytes, debugName, /*countedInUsage*/ false);

		const D3D12_HEAP_DESC heapDesc
		{
			.SizeInBytes = sizeInBytes,
			.Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT },
			.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT, // @TODO: MSAAリソースを配置する場合は4MB。
			.Flags = D3D12_HEAP_FLAG_NONE // ResourceHeapTier2前提: 全リソースタイプを配置可能。
		};

		TRefCountPtr<ID3D12Heap> heap{};
		if (FAILED(_device->CreateHeap(&heapDesc, IID_PPV_ARGS(heap.GetInitAddress()))))
		{
			return HeapHandle{};
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(debugName) };
		d3d12::SetDebugObjectName(heap.Get(), debugName ? utf8DebugName.Get() : nullptr);

		// 作成時の既定は NORMAL なので、それ以外のときだけ設定する。
		if (priority != ResidencyPriority::Normal)
		{
			ID3D12Pageable* const pageable{ heap.Get() };
			const D3D12_RESIDENCY_PRIORITY d3d12Priority{ ToD3D12ResidencyPriority(priority) };
			[[maybe_unused]] const HRESULT priorityHr{ _device->SetResidencyPriority(1, &pageable, &d3d12Priority) };
			ZEN_ASSERT(SUCCEEDED(priorityHr));
		}

		const HeapHandle handle{ _heaps.Allocate() };
		HeapSlotD3D12& slot{ _heaps.Get(handle) };
		slot.heap = std::move(heap);
		slot.sizeInBytes = sizeInBytes;
		return handle;
	}

	void DeviceD3D12::DestroyHeap(HeapHandle handle)
	{
		HeapSlotD3D12& slot{ _heaps.Get(handle) };
		DeferObject(std::move(slot.heap));
		_heaps.Free(handle);
	}

	void DeviceD3D12::BindWellKnownBufferSrv(const WellKnownSrv slot, const BufferHandle buffer)
	{
		const uint32_t index{ static_cast<uint32_t>(slot) };
		ZEN_EXPECTS(index < WellKnownSrvSlotCount);
		ID3D12Resource* resource{ nullptr };
		uint64_t sizeInBytes{ 4 };
		if (buffer.IsValid())
		{
			const BufferSlotD3D12& bufferSlot{ _buffers.Get(buffer) };
			resource = bufferSlot.resource.Get();
			sizeInBytes = bufferSlot.desc.sizeInBytes;
		}
		const D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
		{
			.Format = DXGI_FORMAT_R32_TYPELESS,
			.ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
			.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
			.Buffer =
			{
				.FirstElement = 0,
				.NumElements = static_cast<UINT>(sizeInBytes / 4),
				.StructureByteStride = 0,
				.Flags = D3D12_BUFFER_SRV_FLAG_RAW
			}
		};
		_device->CreateShaderResourceView(resource, &srvDesc, _bindlessResources.GetCpuHandle(index));
	}

	HeapHandle DeviceD3D12::CreateTileHeap(const uint64_t sizeInBytes, const char8_t* debugName)
	{
		ZEN_EXPECTS(sizeInBytes > 0 && sizeInBytes % ReservedTileSizeInBytes == 0);
		const HeapHandle handle{ CreateHeap(sizeInBytes, ResidencyPriority::Normal, debugName) };
		if (handle.IsValid())
		{
			_heaps.Get(handle).tileHeap = true;
		}
		return handle;
	}

	TextureHandle DeviceD3D12::CreateReservedTexture(const TextureCreateDesc& desc)
	{
		AssertResourceOwnerThread();
		ZEN_EXPECTS(desc.dimension == TextureDimension::Texture2D && desc.depthOrArraySize == 1 && desc.numSamples == 1);
		ZEN_EXPECTS_MSG(!IsGpuWrittenTextureUsage(desc.usage), u8"予約テクスチャはシェーダ読み取り専用(RT/深度/UAV 不可)");
		ZEN_EXPECTS(desc.numMipLevels <= MaxReservedTextureMips);

		const D3D12_RESOURCE_DESC1 desc1{ ToD3D12TextureDesc(desc) };
		D3D12_RESOURCE_DESC resourceDesc{};
		std::memcpy(&resourceDesc, &desc1, sizeof(resourceDesc)); // DESC1 は DESC の後ろに SamplerFeedbackMipRegion を足した形
		resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE; // 予約リソースの必須レイアウト
		// 同時アクセス(= レイアウトは COMMON 固定): コピーキューが mip を書く間に描画キューが別の mip を読める。
		// コピーキューはレイアウト遷移ができないので、COMMON のまま全キューで読み書きする(同期はフェンス)。
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;

		TRefCountPtr<ID3D12Resource> resource{};
		if (FAILED(_device->CreateReservedResource2(&resourceDesc, D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr,
			0, nullptr, IID_PPV_ARGS(resource.GetInitAddress()))))
		{
			return TextureHandle{};
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		d3d12::SetDebugObjectName(resource.Get(), desc.debugName ? utf8DebugName.Get() : nullptr);

		// タイル構成(mip ごとのタイル数・mip tail)。
		UINT numTiles{ 0 };
		D3D12_PACKED_MIP_INFO packed{};
		D3D12_TILE_SHAPE shape{};
		UINT subresourceCount{ desc.numMipLevels };
		D3D12_SUBRESOURCE_TILING subresourceTilings[MaxReservedTextureMips]{};
		_device->GetResourceTiling(resource.Get(), &numTiles, &packed, &shape, &subresourceCount, 0, subresourceTilings);

		ReservedTextureTiling tiling{};
		tiling.tileWidthTexels = shape.WidthInTexels;
		tiling.tileHeightTexels = shape.HeightInTexels;
		tiling.numStandardMips = static_cast<uint8_t>(packed.NumStandardMips);
		tiling.numPackedMips = static_cast<uint8_t>(packed.NumPackedMips);
		tiling.packedTileCount = packed.NumPackedMips > 0 ? packed.NumTilesForPackedMips : 0u;
		for (uint32_t mip{ 0 }; mip < tiling.numStandardMips; ++mip)
		{
			tiling.mipWidthInTiles[mip] = subresourceTilings[mip].WidthInTiles;
			tiling.mipHeightInTiles[mip] = subresourceTilings[mip].HeightInTiles;
		}

		const TextureHandle handle{ RegisterTexture(std::move(resource), desc) };
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		slot.reserved = true;
		slot.tiling = tiling;
		return handle;
	}

	const ReservedTextureTiling& DeviceD3D12::GetReservedTextureTiling(const TextureHandle handle) const
	{
		const TextureSlotD3D12& slot{ _textures.Get(handle) };
		ZEN_EXPECTS(slot.reserved);
		return slot.tiling;
	}

	void DeviceD3D12::UpdateReservedTextureMappings(const CommandQueueType queue, const TextureHandle texture,
		const Span<const ReservedTileMapping> mappings)
	{
		AssertResourceOwnerThread();
		TextureSlotD3D12& slot{ _textures.Get(texture) };
		ZEN_EXPECTS(slot.reserved);
		ID3D12CommandQueue* const commandQueue{ GetQueue(queue).GetD3D12CommandQueue() };

		for (const ReservedTileMapping& mapping : mappings)
		{
			const uint32_t totalTiles{ mapping.packedMipTail ? slot.tiling.packedTileCount : slot.tiling.MipTileCount(mapping.mip) };
			ZEN_EXPECTS(mapping.firstTile < totalTiles);
			const uint32_t tileCount{ mapping.tileCount != 0 ? mapping.tileCount : totalTiles - mapping.firstTile };
			ZEN_EXPECTS(tileCount > 0 && mapping.firstTile + tileCount <= totalTiles);

			// 開始座標: mip 内の線形タイル index → (x, y)。領域は Box なし(NumTiles 枚を行優先で辿る)。
			// mip tail はタイル座標を持たないので X に通し番号を入れる(D3D12 の規約)。
			D3D12_TILED_RESOURCE_COORDINATE start{};
			start.Subresource = mapping.packedMipTail ? slot.tiling.FirstPackedMip() : mapping.mip;
			if (mapping.packedMipTail)
			{
				start.X = mapping.firstTile;
			}
			else
			{
				const uint32_t widthInTiles{ slot.tiling.mipWidthInTiles[mapping.mip] };
				start.X = mapping.firstTile % widthInTiles;
				start.Y = mapping.firstTile / widthInTiles;
			}
			D3D12_TILE_REGION_SIZE region{};
			region.NumTiles = tileCount;
			region.UseBox = FALSE;

			const UINT rangeTileCount{ tileCount };
			if (mapping.heap.IsValid())
			{
				const HeapSlotD3D12& heapSlot{ _heaps.Get(mapping.heap) };
				ZEN_EXPECTS(heapSlot.tileHeap);
				ZEN_EXPECTS(static_cast<uint64_t>(mapping.heapTileOffset + tileCount) * ReservedTileSizeInBytes <= heapSlot.sizeInBytes);
				const D3D12_TILE_RANGE_FLAGS flags{ D3D12_TILE_RANGE_FLAG_NONE };
				const UINT heapOffset{ mapping.heapTileOffset };
				commandQueue->UpdateTileMappings(slot.resource.Get(), 1, &start, &region, heapSlot.heap.Get(),
					1, &flags, &heapOffset, &rangeTileCount, D3D12_TILE_MAPPING_FLAG_NONE);
				slot.mappedTileCount += tileCount;
			}
			else
			{
				const D3D12_TILE_RANGE_FLAGS flags{ D3D12_TILE_RANGE_FLAG_NULL };
				commandQueue->UpdateTileMappings(slot.resource.Get(), 1, &start, &region, nullptr,
					1, &flags, nullptr, &rangeTileCount, D3D12_TILE_MAPPING_FLAG_NONE);
				slot.mappedTileCount -= (std::min)(slot.mappedTileCount, tileCount);
			}
		}
	}

	MemoryRequirements DeviceD3D12::GetTextureMemoryRequirements(const TextureDesc& desc) const
	{
		const D3D12_RESOURCE_DESC1 resourceDesc{ ToD3D12TextureDesc(desc) };
		const D3D12_RESOURCE_ALLOCATION_INFO info{ _device->GetResourceAllocationInfo2(0, 1, &resourceDesc, nullptr) };
		return MemoryRequirements{ .sizeInBytes = info.SizeInBytes, .alignment = info.Alignment };
	}

	namespace
	{
		// TextureViewDesc の Default 群をリソースの TextureDesc から実値へ解決する(ビューキャッシュのキーは正規形)。
		// 併せて範囲/次元の整合を検証する。
		[[nodiscard]] TextureViewDesc CanonicalizeTextureViewDesc(const TextureDesc& textureDesc, const TextureViewDesc& viewDesc)
		{
			TextureViewDesc canonical{ viewDesc };

			if (canonical.dimension == TextureViewDimension::Default)
			{
				switch (textureDesc.dimension)
				{
				case TextureDimension::Texture1D:
					canonical.dimension = TextureViewDimension::Texture1D;
					break;
				case TextureDimension::Texture3D:
					canonical.dimension = TextureViewDimension::Texture3D;
					break;
				case TextureDimension::Texture2D:
				default:
					canonical.dimension = textureDesc.depthOrArraySize > 1
						? TextureViewDimension::Texture2DArray : TextureViewDimension::Texture2D;
					break;
				}
			}
			if (canonical.colorSpace == TextureViewColorSpace::Default)
			{
				canonical.colorSpace = textureDesc.srgb ? TextureViewColorSpace::Srgb : TextureViewColorSpace::Linear;
			}
			// アスペクト: 深度フォーマットの Depth は Default と同じもの(既定 SRV = 深度プレーン)。
			// Stencil はステンシルを持つフォーマットにのみ許す(2D/2DArray の PlaneSlice=1)。
			if (canonical.aspect == TextureViewAspect::Depth)
			{
				canonical.aspect = TextureViewAspect::Default;
			}
			if (canonical.aspect == TextureViewAspect::Stencil)
			{
				ZEN_EXPECTS(IsStencilFormat(textureDesc.format));
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture2D);
				// ステンシルビューに sRGB の概念は無い。正規形を 1 つにするため Linear へ寄せる。
				canonical.colorSpace = TextureViewColorSpace::Linear;
			}
			// 下限検証は「0 = 残り全部」を解決する減算より**前**に行う
			// (baseMip >= numMipLevels のまま減算すると underflow した値が正規形として流れてしまう)。
			ZEN_EXPECTS(canonical.baseMip < textureDesc.numMipLevels);
			ZEN_EXPECTS(canonical.firstSlice < textureDesc.depthOrArraySize);

			if (canonical.mipCount == 0)
			{
				canonical.mipCount = static_cast<uint8_t>(textureDesc.numMipLevels - canonical.baseMip);
			}
			if (canonical.sliceCount == 0)
			{
				canonical.sliceCount = static_cast<uint16_t>(textureDesc.depthOrArraySize - canonical.firstSlice);
			}

			// 上限検証。
			ZEN_EXPECTS(canonical.baseMip + canonical.mipCount <= textureDesc.numMipLevels);
			ZEN_EXPECTS(canonical.firstSlice + canonical.sliceCount <= textureDesc.depthOrArraySize);

			// 次元の整合検証。TextureCube は D3D12 の TEXTURECUBE が FirstArraySlice を持てないため厳しめに
			// (6 スライスちょうど・先頭から。TextureCubeArray は用途が出た時に追加する)。
			switch (canonical.dimension)
			{
			case TextureViewDimension::Texture1D:
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture1D);
				break;
			case TextureViewDimension::Texture3D:
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture3D);
				break;
			case TextureViewDimension::TextureCube:
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture2D);
				ZEN_EXPECTS(textureDesc.depthOrArraySize == 6);
				ZEN_EXPECTS(canonical.firstSlice == 0 && canonical.sliceCount == 6);
				break;
			case TextureViewDimension::Texture2D:
				// TEXTURE2D SRV は FirstArraySlice を持てず先頭スライス固定になるため、
				// 配列リソースには許可しない(スライス選択は Texture2DArray ビューで表現する)。
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture2D);
				ZEN_EXPECTS(textureDesc.depthOrArraySize == 1);
				break;
			case TextureViewDimension::Texture2DArray:
			default:
				ZEN_EXPECTS(textureDesc.dimension == TextureDimension::Texture2D);
				break;
			}
			return canonical;
		}
	}

	DescriptorIndex DeviceD3D12::GetSrvIndex(TextureHandle handle, const TextureViewDesc& viewDesc)
	{
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		ZEN_EXPECTS(EnumContainsFlags(slot.desc.usage, TextureUsage::ShaderResource));

		// 既定ビューの正規形と一致する要求は必ず既定の index を返す(同一ビューのディスクリプタ重複と、
		// TextureViewDesc{} が引数なし版と別 index になる事故の防止。キャッシュには既定を入れない)。
		const TextureViewDesc canonical{ CanonicalizeTextureViewDesc(slot.desc, viewDesc) };
		if (canonical == CanonicalizeTextureViewDesc(slot.desc, TextureViewDesc{}))
		{
			return slot.srvIndex;
		}

		for (const auto& [key, index] : slot.srvViews)
		{
			if (key == canonical)
			{
				return index;
			}
		}

		// ステンシルプレーンは別フォーマット(X32_TYPELESS_G8X24_UINT)+ PlaneSlice=1。キューブ/1D/3D では作れない。
		const bool stencilPlane{ canonical.aspect == TextureViewAspect::Stencil };
		const UINT planeSlice{ stencilPlane ? 1u : 0u };
		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
		{
			.Format = stencilPlane
				? d3d12::ToStencilSrvFormat(slot.desc.format)
				: d3d12::ToSrvFormat(slot.desc.format, canonical.colorSpace == TextureViewColorSpace::Srgb),
			.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
		};
		switch (canonical.dimension)
		{
		case TextureViewDimension::Texture1D:
			ZEN_EXPECTS(!stencilPlane);
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
			srvDesc.Texture1D = { .MostDetailedMip = canonical.baseMip, .MipLevels = canonical.mipCount, .ResourceMinLODClamp = 0.0f };
			break;
		case TextureViewDimension::Texture3D:
			ZEN_EXPECTS(!stencilPlane);
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
			srvDesc.Texture3D = { .MostDetailedMip = canonical.baseMip, .MipLevels = canonical.mipCount, .ResourceMinLODClamp = 0.0f };
			break;
		case TextureViewDimension::TextureCube:
			ZEN_EXPECTS(!stencilPlane);
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
			srvDesc.TextureCube = { .MostDetailedMip = canonical.baseMip, .MipLevels = canonical.mipCount, .ResourceMinLODClamp = 0.0f };
			break;
		case TextureViewDimension::Texture2DArray:
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
			srvDesc.Texture2DArray =
			{
				.MostDetailedMip = canonical.baseMip,
				.MipLevels = canonical.mipCount,
				.FirstArraySlice = canonical.firstSlice,
				.ArraySize = canonical.sliceCount,
				.PlaneSlice = planeSlice,
				.ResourceMinLODClamp = 0.0f
			};
			break;
		case TextureViewDimension::Texture2D:
		default:
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D = { .MostDetailedMip = canonical.baseMip, .MipLevels = canonical.mipCount, .PlaneSlice = planeSlice, .ResourceMinLODClamp = 0.0f };
			break;
		}

		AssertResourceOwnerThread(); // 遅延生成(キャッシュミス)は記録スレッド不可
		const uint32_t index{ _bindlessResources.AllocateIndex() };
		_device->CreateShaderResourceView(slot.resource.Get(), &srvDesc, _bindlessResources.GetCpuHandle(index));
		slot.srvViews.emplace_back(canonical, index);
		return index;
	}

	DescriptorIndex DeviceD3D12::GetUavIndex(TextureHandle handle, const TextureViewDesc& viewDesc)
	{
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		ZEN_EXPECTS(EnumContainsFlags(slot.desc.usage, TextureUsage::UnorderedAccess));

		// UAV は単一 mip(D3D12 の MipSlice)。dimension は 2D/2DArray/1D/3D のみ(TextureCube UAV は無い)。
		const TextureViewDesc canonical{ CanonicalizeTextureViewDesc(slot.desc, viewDesc) };
		ZEN_EXPECTS(canonical.mipCount == 1);
		ZEN_EXPECTS(canonical.dimension != TextureViewDimension::TextureCube);

		// 全 slice かつ既定次元の要求のみ、生成済みの per-mip UAV(既定)を返す。次元が異なる要求
		// (非配列テクスチャの Texture2DArray ビュー等。SPD が使う)は既定と別のディスクリプタ型なので
		// 早期 return せず個別に作る(既定は Texture2D なので RWTexture2DArray と互換でない)。
		const TextureViewDimension defaultDimension{ CanonicalizeTextureViewDesc(slot.desc, TextureViewDesc{}).dimension };
		if (canonical.dimension == defaultDimension
			&& canonical.firstSlice == 0 && canonical.sliceCount == slot.desc.depthOrArraySize)
		{
			return slot.uavIndices[canonical.baseMip];
		}

		for (const auto& [key, index] : slot.uavViews)
		{
			if (key == canonical)
			{
				return index;
			}
		}

		const d3d12::FormatMapping& mapping{ d3d12::GetFormatMapping(slot.desc.format) };
		D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = mapping.srv };
		switch (canonical.dimension)
		{
		case TextureViewDimension::Texture1D:
			uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D;
			uavDesc.Texture1D = { .MipSlice = canonical.baseMip };
			break;
		case TextureViewDimension::Texture3D:
			uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
			uavDesc.Texture3D = { .MipSlice = canonical.baseMip, .FirstWSlice = canonical.firstSlice,
				.WSize = canonical.sliceCount };
			break;
		case TextureViewDimension::Texture2DArray:
			uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
			uavDesc.Texture2DArray = { .MipSlice = canonical.baseMip, .FirstArraySlice = canonical.firstSlice,
				.ArraySize = canonical.sliceCount, .PlaneSlice = 0 };
			break;
		case TextureViewDimension::Texture2D:
		default:
			uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D = { .MipSlice = canonical.baseMip, .PlaneSlice = 0 };
			break;
		}

		AssertResourceOwnerThread(); // 遅延生成(キャッシュミス)は記録スレッド不可
		const uint32_t index{ _bindlessResources.AllocateIndex() };
		_device->CreateUnorderedAccessView(slot.resource.Get(), nullptr, &uavDesc, _bindlessResources.GetCpuHandle(index));
		slot.uavViews.emplace_back(canonical, index);
		return index;
	}

	CpuDescriptor DeviceD3D12::GetRtvDescriptor(TextureHandle handle, uint8_t mipLevel, uint16_t firstSlice, uint16_t sliceCount)
	{
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		ZEN_EXPECTS(mipLevel < slot.rtvs.size());
		ZEN_EXPECTS(firstSlice < slot.desc.depthOrArraySize);
		const uint16_t resolvedCount{ sliceCount != 0
			? sliceCount : static_cast<uint16_t>(slot.desc.depthOrArraySize - firstSlice) };
		ZEN_EXPECTS(firstSlice + resolvedCount <= slot.desc.depthOrArraySize);

		// 全 slice は生成済みの per-mip RTV(既定)を返す。
		if (firstSlice == 0 && resolvedCount == slot.desc.depthOrArraySize)
		{
			return slot.rtvs[mipLevel];
		}

		const TextureViewDesc key{ TextureViewDimension::Texture2DArray, TextureViewColorSpace::Default,
			mipLevel, 1, firstSlice, resolvedCount };
		for (const auto& [viewKey, descriptor] : slot.rtvViews)
		{
			if (viewKey == key)
			{
				return descriptor;
			}
		}

		D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{ .Format = d3d12::ToRtvFormat(slot.desc.format, slot.desc.srgb) };
		rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
		rtvDesc.Texture2DArray = { .MipSlice = mipLevel, .FirstArraySlice = firstSlice,
			.ArraySize = resolvedCount, .PlaneSlice = 0 };

		AssertResourceOwnerThread(); // 遅延生成(キャッシュミス)は記録スレッド不可
		const CpuDescriptor descriptor{ _rtvAllocator.Allocate() };
		_device->CreateRenderTargetView(slot.resource.Get(), &rtvDesc, descriptor.handle);
		slot.rtvViews.emplace_back(key, descriptor);
		return descriptor;
	}

	CpuDescriptor DeviceD3D12::GetDsvDescriptor(TextureHandle handle, uint8_t mipLevel, uint16_t firstSlice, uint16_t sliceCount, bool readOnly)
	{
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		ZEN_EXPECTS(mipLevel < slot.dsvs.size());
		ZEN_EXPECTS(firstSlice < slot.desc.depthOrArraySize);
		const uint16_t resolvedCount{ sliceCount != 0
			? sliceCount : static_cast<uint16_t>(slot.desc.depthOrArraySize - firstSlice) };
		ZEN_EXPECTS(firstSlice + resolvedCount <= slot.desc.depthOrArraySize);

		if (firstSlice == 0 && resolvedCount == slot.desc.depthOrArraySize)
		{
			return readOnly ? slot.readOnlyDsvs[mipLevel] : slot.dsvs[mipLevel];
		}

		const TextureViewDesc key{ TextureViewDimension::Texture2DArray, TextureViewColorSpace::Default,
			mipLevel, 1, firstSlice, resolvedCount };
		std::vector<std::pair<TextureViewDesc, CpuDescriptor>>& cache{ readOnly ? slot.readOnlyDsvViews : slot.dsvViews };
		for (const auto& [viewKey, descriptor] : cache)
		{
			if (viewKey == key)
			{
				return descriptor;
			}
		}

		const d3d12::FormatMapping& mapping{ d3d12::GetFormatMapping(slot.desc.format) };
		D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc
		{
			.Format = mapping.rtvOrDsv,
			.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY,
			.Flags = readOnly ? d3d12::ToReadOnlyDsvFlags(slot.desc.format) : D3D12_DSV_FLAG_NONE
		};
		dsvDesc.Texture2DArray = { .MipSlice = mipLevel, .FirstArraySlice = firstSlice, .ArraySize = resolvedCount };

		AssertResourceOwnerThread(); // 遅延生成(キャッシュミス)は記録スレッド不可
		const CpuDescriptor descriptor{ _dsvAllocator.Allocate() };
		_device->CreateDepthStencilView(slot.resource.Get(), &dsvDesc, descriptor.handle);
		cache.emplace_back(key, descriptor);
		return descriptor;
	}

	void DeviceD3D12::CreateTextureViews(TextureSlotD3D12& slot)
	{
		const TextureDesc& desc{ slot.desc };
		const d3d12::FormatMapping& mapping{ d3d12::GetFormatMapping(desc.format) };
		const bool isArray{ desc.dimension == TextureDimension::Texture2D && desc.depthOrArraySize > 1 };

		if (EnumContainsFlags(desc.usage, TextureUsage::ShaderResource))
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
			{
				.Format = d3d12::ToSrvFormat(desc.format, desc.srgb),
				.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
			};

			switch (desc.dimension)
			{
			case TextureDimension::Texture1D:
				srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
				srvDesc.Texture1D = { .MostDetailedMip = 0, .MipLevels = desc.numMipLevels, .ResourceMinLODClamp = 0.0f };
				break;
			case TextureDimension::Texture3D:
				srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
				srvDesc.Texture3D = { .MostDetailedMip = 0, .MipLevels = desc.numMipLevels, .ResourceMinLODClamp = 0.0f };
				break;
			case TextureDimension::Texture2D:
			default:
				if (isArray)
				{
					srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
					srvDesc.Texture2DArray =
					{
						.MostDetailedMip = 0,
						.MipLevels = desc.numMipLevels,
						.FirstArraySlice = 0,
						.ArraySize = desc.depthOrArraySize,
						.PlaneSlice = 0,
						.ResourceMinLODClamp = 0.0f
					};
				}
				else
				{
					srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
					srvDesc.Texture2D = { .MostDetailedMip = 0, .MipLevels = desc.numMipLevels, .PlaneSlice = 0, .ResourceMinLODClamp = 0.0f };
				}
				break;
			}

			slot.srvIndex = _bindlessResources.AllocateIndex();
			_device->CreateShaderResourceView(slot.resource.Get(), &srvDesc, _bindlessResources.GetCpuHandle(slot.srvIndex));
		}

		if (EnumContainsFlags(desc.usage, TextureUsage::UnorderedAccess))
		{
			slot.uavIndices.resize(desc.numMipLevels, InvalidBindlessIndex);
			for (uint32_t mip{ 0 }; mip < desc.numMipLevels; ++mip)
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = mapping.srv };
				switch (desc.dimension)
				{
				case TextureDimension::Texture1D:
					uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D;
					uavDesc.Texture1D = { .MipSlice = mip };
					break;
				case TextureDimension::Texture3D:
					uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
					uavDesc.Texture3D = { .MipSlice = mip, .FirstWSlice = 0, .WSize = static_cast<UINT>(-1) };
					break;
				case TextureDimension::Texture2D:
				default:
					if (isArray)
					{
						uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
						uavDesc.Texture2DArray = { .MipSlice = mip, .FirstArraySlice = 0, .ArraySize = desc.depthOrArraySize, .PlaneSlice = 0 };
					}
					else
					{
						uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
						uavDesc.Texture2D = { .MipSlice = mip, .PlaneSlice = 0 };
					}
					break;
				}

				slot.uavIndices[mip] = _bindlessResources.AllocateIndex();
				_device->CreateUnorderedAccessView(slot.resource.Get(), nullptr, &uavDesc, _bindlessResources.GetCpuHandle(slot.uavIndices[mip]));
			}
		}

		if (EnumContainsFlags(desc.usage, TextureUsage::RenderTarget))
		{
			slot.rtvs.resize(desc.numMipLevels);
			for (uint32_t mip{ 0 }; mip < desc.numMipLevels; ++mip)
			{
				D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{ .Format = d3d12::ToRtvFormat(desc.format, desc.srgb) };
				if (isArray)
				{
					rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
					rtvDesc.Texture2DArray = { .MipSlice = mip, .FirstArraySlice = 0, .ArraySize = desc.depthOrArraySize, .PlaneSlice = 0 };
				}
				else
				{
					rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
					rtvDesc.Texture2D = { .MipSlice = mip, .PlaneSlice = 0 };
				}

				slot.rtvs[mip] = _rtvAllocator.Allocate();
				_device->CreateRenderTargetView(slot.resource.Get(), &rtvDesc, slot.rtvs[mip].handle);
			}
		}

		if (EnumContainsFlags(desc.usage, TextureUsage::DepthStencil))
		{
			slot.dsvs.resize(desc.numMipLevels);
			for (uint32_t mip{ 0 }; mip < desc.numMipLevels; ++mip)
			{
				D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc
				{
					.Format = mapping.rtvOrDsv,
					.ViewDimension = isArray ? D3D12_DSV_DIMENSION_TEXTURE2DARRAY : D3D12_DSV_DIMENSION_TEXTURE2D,
					.Flags = D3D12_DSV_FLAG_NONE
				};
				if (isArray)
				{
					dsvDesc.Texture2DArray = { .MipSlice = mip, .FirstArraySlice = 0, .ArraySize = desc.depthOrArraySize };
				}
				else
				{
					dsvDesc.Texture2D = { .MipSlice = mip };
				}

				slot.dsvs[mip] = _dsvAllocator.Allocate();
				_device->CreateDepthStencilView(slot.resource.Get(), &dsvDesc, slot.dsvs[mip].handle);
			}

			// 読み取り専用 DSV(深度/ステンシルテストのみのパス用。DEPTH_STENCIL_READ レイアウトでバインドできる)。
			slot.readOnlyDsvs.resize(desc.numMipLevels);
			for (uint32_t mip{ 0 }; mip < desc.numMipLevels; ++mip)
			{
				D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc
				{
					.Format = mapping.rtvOrDsv,
					.ViewDimension = isArray ? D3D12_DSV_DIMENSION_TEXTURE2DARRAY : D3D12_DSV_DIMENSION_TEXTURE2D,
					.Flags = d3d12::ToReadOnlyDsvFlags(desc.format)
				};
				if (isArray)
				{
					dsvDesc.Texture2DArray = { .MipSlice = mip, .FirstArraySlice = 0, .ArraySize = desc.depthOrArraySize };
				}
				else
				{
					dsvDesc.Texture2D = { .MipSlice = mip };
				}

				slot.readOnlyDsvs[mip] = _dsvAllocator.Allocate();
				_device->CreateDepthStencilView(slot.resource.Get(), &dsvDesc, slot.readOnlyDsvs[mip].handle);
			}
		}
	}

	SamplerFeedbackHandle DeviceD3D12::CreateSamplerFeedback(const SamplerFeedbackDesc& desc)
	{
		AssertResourceOwnerThread();
		if (!_supportsSamplerFeedback || !desc.pairedTexture.IsValid())
		{
			return SamplerFeedbackHandle{};
		}
		const TextureSlotD3D12& paired{ _textures.Get(desc.pairedTexture) };
		ZEN_EXPECTS(paired.desc.dimension == TextureDimension::Texture2D && paired.desc.depthOrArraySize == 1);
		ZEN_EXPECTS(desc.mipRegionWidth >= 4 && desc.mipRegionHeight >= 4);

		D3D12_RESOURCE_DESC1 resourceDesc{};
		resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		resourceDesc.Width = paired.desc.width;
		resourceDesc.Height = paired.desc.height;
		resourceDesc.DepthOrArraySize = 1;
		resourceDesc.MipLevels = paired.desc.numMipLevels;
		resourceDesc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
		resourceDesc.SampleDesc = { .Count = 1, .Quality = 0 };
		resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		resourceDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		resourceDesc.SamplerFeedbackMipRegion = { .Width = desc.mipRegionWidth, .Height = desc.mipRegionHeight, .Depth = 1 };

		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		const char8_t* const debugName{ desc.debugName ? utf8DebugName.Get() : nullptr };
		TRefCountPtr<D3D12MA::Allocation> allocation{};
		TRefCountPtr<ID3D12Resource> resource{};
		if (FAILED(AllocateResource(*_allocator.Get(), D3D12_HEAP_TYPE_DEFAULT, resourceDesc, D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS,
			nullptr, debugName, allocation, resource)))
		{
			return SamplerFeedbackHandle{};
		}

		// クリア用の CPU 専用ディスクリプタ(ClearUnorderedAccessViewUint はシェーダ非可視ヒープのハンドルも要る)。
		const D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 1,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, .NodeMask = 0 };
		TRefCountPtr<ID3D12DescriptorHeap> clearHeap{};
		if (FAILED(_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(clearHeap.GetInitAddress()))))
		{
			return SamplerFeedbackHandle{};
		}

		const SamplerFeedbackHandle handle{ _samplerFeedbacks.Allocate() };
		SamplerFeedbackSlotD3D12& slot{ _samplerFeedbacks.Get(handle) };
		slot.uavIndex = _bindlessResources.AllocateIndex();
		_device->CreateSamplerFeedbackUnorderedAccessView(paired.resource.Get(), resource.Get(), _bindlessResources.GetCpuHandle(slot.uavIndex));
		_device->CreateSamplerFeedbackUnorderedAccessView(paired.resource.Get(), resource.Get(), clearHeap->GetCPUDescriptorHandleForHeapStart());
		slot.resource = std::move(resource);
		slot.allocation = std::move(allocation);
		slot.clearHeap = std::move(clearHeap);
		slot.pairedTexture = desc.pairedTexture;
		slot.resolvedWidth = (paired.desc.width + desc.mipRegionWidth - 1) / desc.mipRegionWidth;
		slot.resolvedHeight = (paired.desc.height + desc.mipRegionHeight - 1) / desc.mipRegionHeight;
		return handle;
	}

	void DeviceD3D12::DestroySamplerFeedback(SamplerFeedbackHandle handle)
	{
		AssertResourceOwnerThread();
		SamplerFeedbackSlotD3D12& slot{ _samplerFeedbacks.Get(handle) };
		DeferObject(std::move(slot.resource), std::move(slot.allocation));
		DeferObject(TRefCountPtr<IUnknown>{ slot.clearHeap.Get() });
		slot.clearHeap = nullptr;
		if (slot.uavIndex != InvalidBindlessIndex)
		{
			DeferBindlessIndex(slot.uavIndex);
		}
		_samplerFeedbacks.Free(handle);
	}

	void DeviceD3D12::DestroyTexture(TextureHandle handle)
	{
		AssertResourceOwnerThread();
		TextureSlotD3D12& slot{ _textures.Get(handle) };

		// リソース本体と、そのビュー(bindless index / RTV / DSV)を 1 件ずつ回収リングへ。順序は同じフェンス値なので任意。
		DeferObject(std::move(slot.resource), std::move(slot.allocation));
		if (slot.srvIndex != InvalidBindlessIndex)
		{
			DeferBindlessIndex(slot.srvIndex);
		}
		for (const uint32_t uavIndex : slot.uavIndices)
		{
			DeferBindlessIndex(uavIndex);
		}
		for (const auto& [viewDesc, viewIndex] : slot.srvViews)
		{
			DeferBindlessIndex(viewIndex);
		}
		for (const auto& [viewDesc, viewIndex] : slot.uavViews)
		{
			DeferBindlessIndex(viewIndex);
		}
		for (const CpuDescriptor& rtv : slot.rtvs)
		{
			DeferRtv(rtv);
		}
		for (const auto& [viewKey, descriptor] : slot.rtvViews)
		{
			DeferRtv(descriptor);
		}
		for (const CpuDescriptor& dsv : slot.dsvs)
		{
			DeferDsv(dsv);
		}
		for (const CpuDescriptor& dsv : slot.readOnlyDsvs)
		{
			DeferDsv(dsv);
		}
		for (const auto& [viewKey, descriptor] : slot.dsvViews)
		{
			DeferDsv(descriptor);
		}
		for (const auto& [viewKey, descriptor] : slot.readOnlyDsvViews)
		{
			DeferDsv(descriptor);
		}

		_textures.Free(handle);
	}

	TextureHandle DeviceD3D12::RegisterSwapChainTexture(ID3D12Resource* resource, TextureFormat format)
	{
		d3d12::SetDebugObjectName(resource, u8"SwapChainBackBuffer");
		const D3D12_RESOURCE_DESC resourceDesc{ resource->GetDesc() };

		const TextureHandle handle{ _textures.Allocate() };
		TextureSlotD3D12& slot{ _textures.Get(handle) };
		slot.resource = resource;
		slot.desc.width = static_cast<uint32_t>(resourceDesc.Width);
		slot.desc.height = resourceDesc.Height;
		slot.desc.depthOrArraySize = resourceDesc.DepthOrArraySize;
		slot.desc.format = format;
		slot.desc.numMipLevels = static_cast<uint8_t>(resourceDesc.MipLevels);
		slot.desc.numSamples = static_cast<uint8_t>(resourceDesc.SampleDesc.Count);
		slot.desc.dimension = TextureDimension::Texture2D;
		slot.desc.usage = TextureUsage::RenderTarget;

		slot.rtvs.resize(1);
		const D3D12_RENDER_TARGET_VIEW_DESC rtvDesc
		{
			.Format = resourceDesc.Format,
			.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D,
			.Texture2D = {.MipSlice = 0, .PlaneSlice = 0 }
		};
		slot.rtvs[0] = _rtvAllocator.Allocate();
		_device->CreateRenderTargetView(resource, &rtvDesc, slot.rtvs[0].handle);

		return handle;
	}

	ID3D12Resource* DeviceD3D12::GetD3D12Resource(const TextureHandle handle) const
	{
		return _textures.Get(handle).resource.Get();
	}

	ID3D12Resource* DeviceD3D12::GetD3D12Resource(const BufferHandle handle) const
	{
		return _buffers.Get(handle).resource.Get();
	}

	D3D12_BARRIER_LAYOUT DeviceD3D12::GetD3D12BarrierLayout(const PipelineAccess access)
	{
		return d3d12::ToTextureLayout(access);
	}

	TextureUploadLayout DeviceD3D12::GetTextureUploadLayout(TextureHandle handle, uint32_t mipLevel) const
	{
		TextureCopyRegion region{};
		region.mipLevel = static_cast<uint8_t>(mipLevel);
		region.sliceCount = 1;
		const TextureUploadLayout layout{ GetTextureUploadLayout(handle, region) };

#if ZEN_BUILD_DEBUG
		// フォーマット表からの計算(唯一の真実)が D3D12 のフットプリントと一致することを、全域版だけ検算する
		// (表の追加ミスや整列規則の食い違いをここで捕まえる)。
		const TextureSlotD3D12& slot{ _textures.Get(handle) };
		const D3D12_RESOURCE_DESC resourceDesc{ slot.resource->GetDesc() };
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		UINT numRows{ 0 };
		UINT64 rowSizeInBytes{ 0 };
		UINT64 totalBytes{ 0 };
		_device->GetCopyableFootprints(&resourceDesc, mipLevel, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);
		ZEN_ASSERT(layout.rowPitchInBytes == footprint.Footprint.RowPitch);
		ZEN_ASSERT(layout.numRows == numRows);
		ZEN_ASSERT(layout.rowSizeInBytes == rowSizeInBytes);
		// 総バイト数は「D3D12 以上」であること。D3D12 は最終行の余白(rowPitch - rowSize)を数えず
		// rowPitch×(numRows−1) + rowSize を返すが、表は行ピッチ×行数で切り上げる。多く見積もる分には
		// ステージングが少し大きくなるだけで安全で、**少なく**見積もったらコピーがはみ出す = それを弾く。
		ZEN_ASSERT(layout.totalBytes >= totalBytes);
#endif
		return layout;
	}

	TextureUploadLayout DeviceD3D12::GetTextureUploadLayout(TextureHandle handle, const TextureCopyRegion& region) const
	{
		const TextureDesc& desc{ _textures.Get(handle).desc };
		const ResolvedTextureCopyRegion resolved{ ResolveTextureCopyRegion(desc, region) };
		// フォーマット表からの計算は GetCopyableFootprints と同じ規則(256/512 整列)。全域版が Debug で検算する。
		return ComputeTextureUploadLayout(desc.format, resolved.width, resolved.height, resolved.depth, resolved.sliceCount);
	}

	//----------------------------------------------------------------------
	// バッファ
	//----------------------------------------------------------------------

	BufferHandle DeviceD3D12::CreateBuffer(const BufferDesc& desc)
	{
		AssertResourceOwnerThread();
		D3D12_RESOURCE_FLAGS flags{ D3D12_RESOURCE_FLAG_NONE };
		if (EnumContainsFlags(desc.usage, BufferUsage::UnorderedAccess))
		{
			flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		}

		// 定数バッファはサイズが256アライン必須。
		const uint64_t sizeInBytes{ EnumContainsFlags(desc.usage, BufferUsage::Constant)
			? (desc.sizeInBytes + 255) & ~255ull
			: desc.sizeInBytes };

		D3D12_HEAP_TYPE heapType{ D3D12_HEAP_TYPE_DEFAULT };
		switch (desc.memory)
		{
		case MemoryAccess::Upload:   heapType = D3D12_HEAP_TYPE_UPLOAD; break;
		case MemoryAccess::Readback: heapType = D3D12_HEAP_TYPE_READBACK; break;
		case MemoryAccess::GpuOnly:
		default: break;
		}

		const D3D12_RESOURCE_DESC1 resourceDesc
		{
			.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
			.Alignment = 0,
			.Width = sizeInBytes,
			.Height = 1,
			.DepthOrArraySize = 1,
			.MipLevels = 1,
			.Format = DXGI_FORMAT_UNKNOWN,
			.SampleDesc = {.Count = 1, .Quality = 0 },
			.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
			.Flags = flags,
			.SamplerFeedbackMipRegion = {}
		};

		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		TRefCountPtr<D3D12MA::Allocation> allocation{};
		TRefCountPtr<ID3D12Resource> resource{};
		const HRESULT hr{ AllocateResource(
			*_allocator.Get(),
			heapType,
			resourceDesc,
			D3D12_BARRIER_LAYOUT_UNDEFINED, // バッファにレイアウトはない。
			nullptr,
			desc.debugName ? utf8DebugName.Get() : nullptr,
			allocation,
			resource) };
		if (FAILED(hr))
		{
			return BufferHandle{};
		}
		if (heapType == D3D12_HEAP_TYPE_DEFAULT)
		{
			WarnIfAllocationExceedsBudget(allocation->GetSize(), desc.debugName ? utf8DebugName.Get() : nullptr, /*countedInUsage*/ true);
		}

		const BufferHandle handle{ _buffers.Allocate() };
		BufferSlotD3D12& slot{ _buffers.Get(handle) };
		slot.allocation = std::move(allocation);
		slot.desc = desc;
		slot.desc.sizeInBytes = sizeInBytes;
		slot.gpuAddress = resource->GetGPUVirtualAddress();

		// Upload/Readbackは永続マップする。
		if (desc.memory != MemoryAccess::GpuOnly)
		{
			resource->Map(0, nullptr, &slot.mappedAddress);
		}

		// raw(ByteAddressBuffer)のbindlessビューを作る。
		if (EnumContainsFlags(desc.usage, BufferUsage::ShaderResource))
		{
			const D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
			{
				.Format = DXGI_FORMAT_R32_TYPELESS,
				.ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
				.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
				.Buffer =
				{
					.FirstElement = 0,
					.NumElements = static_cast<UINT>(sizeInBytes / 4),
					.StructureByteStride = 0,
					.Flags = D3D12_BUFFER_SRV_FLAG_RAW
				}
			};
			slot.srvIndex = _bindlessResources.AllocateIndex();
			_device->CreateShaderResourceView(resource.Get(), &srvDesc, _bindlessResources.GetCpuHandle(slot.srvIndex));
		}

		if (EnumContainsFlags(desc.usage, BufferUsage::UnorderedAccess))
		{
			const D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc
			{
				.Format = DXGI_FORMAT_R32_TYPELESS,
				.ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
				.Buffer =
				{
					.FirstElement = 0,
					.NumElements = static_cast<UINT>(sizeInBytes / 4),
					.StructureByteStride = 0,
					.CounterOffsetInBytes = 0,
					.Flags = D3D12_BUFFER_UAV_FLAG_RAW
				}
			};
			slot.uavIndex = _bindlessResources.AllocateIndex();
			_device->CreateUnorderedAccessView(resource.Get(), nullptr, &uavDesc, _bindlessResources.GetCpuHandle(slot.uavIndex));
		}

		slot.resource = std::move(resource);
		return handle;
	}

	DescriptorIndex DeviceD3D12::CreateBufferRangeSrv(const BufferHandle handle, const uint64_t offsetBytes, const uint64_t sizeBytes)
	{
		AssertResourceOwnerThread();
		const BufferSlotD3D12& slot{ _buffers.Get(handle) };
		constexpr uint64_t kMaxRawElements{ 1ull << 27 }; // D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP
		if (!EnumContainsFlags(slot.desc.usage, BufferUsage::ShaderResource) || (offsetBytes % 16u) != 0 || (sizeBytes % 4u) != 0
			|| sizeBytes == 0 || sizeBytes / 4u > kMaxRawElements || offsetBytes + sizeBytes > slot.desc.sizeInBytes)
		{
			return InvalidBindlessIndex;
		}
		const D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
		{
			.Format = DXGI_FORMAT_R32_TYPELESS,
			.ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
			.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
			.Buffer =
			{
				.FirstElement = offsetBytes / 4u,
				.NumElements = static_cast<UINT>(sizeBytes / 4u),
				.StructureByteStride = 0,
				.Flags = D3D12_BUFFER_SRV_FLAG_RAW
			}
		};
		const DescriptorIndex index{ _bindlessResources.AllocateIndex() };
		_device->CreateShaderResourceView(slot.resource.Get(), &srvDesc, _bindlessResources.GetCpuHandle(index));
		return index;
	}

	void DeviceD3D12::ReleaseBufferRangeSrv(const DescriptorIndex index)
	{
		AssertResourceOwnerThread();
		if (index != InvalidBindlessIndex)
		{
			DeferBindlessIndex(index);
		}
	}

	void DeviceD3D12::DestroyBuffer(BufferHandle handle)
	{
		AssertResourceOwnerThread();
		BufferSlotD3D12& slot{ _buffers.Get(handle) };
		// トランジェントチャンクの登録スロット(RegisterTransientChunk)はデバイス寿命で、ここには来ない前提。
		ZEN_EXPECTS(!slot.transientChunk);

		DeferObject(std::move(slot.resource), std::move(slot.allocation));
		if (slot.srvIndex != InvalidBindlessIndex)
		{
			DeferBindlessIndex(slot.srvIndex);
		}
		if (slot.uavIndex != InvalidBindlessIndex)
		{
			DeferBindlessIndex(slot.uavIndex);
		}

		_buffers.Free(handle);
	}

	BufferHandle DeviceD3D12::RegisterTransientChunk(ID3D12Resource* resource, uint64_t sizeInBytes, DescriptorIndex srvIndex, void* mappedAddress)
	{
		// チャンクはトランジェントアロケータが所有し続ける(AddRef のみ。破棄はデバイス破棄時に一括)。
		// バッファハンドルとして公開することで、トランジェント確保をコピー元(CopyBufferToTexture 等)に使える。
		const BufferHandle handle{ _buffers.Allocate() };
		BufferSlotD3D12& slot{ _buffers.Get(handle) };
		slot.resource = TRefCountPtr<ID3D12Resource>{ resource };
		slot.desc.sizeInBytes = sizeInBytes;
		slot.desc.usage = BufferUsage::CopySrc | BufferUsage::ShaderResource;
		slot.desc.memory = MemoryAccess::Upload;
		slot.desc.debugName = u8"TransientAllocatorChunk";
		slot.gpuAddress = resource->GetGPUVirtualAddress();
		slot.srvIndex = srvIndex;
		slot.mappedAddress = mappedAddress;
		slot.transientChunk = true;
		return handle;
	}

	//----------------------------------------------------------------------
	// PipelineLibrary(PSO バイナリの保存・再利用。Docs/Design/PipelineLibrary.md)
	//----------------------------------------------------------------------

	void SetDefaultPipelineLibraryStore(PipelineLibraryStore* store) noexcept
	{
		g_defaultPipelineLibraryStore = store;
	}

	PipelineLibraryStore* GetDefaultPipelineLibraryStore() noexcept
	{
		return g_defaultPipelineLibraryStore;
	}

	void DeviceD3D12::InitPipelineLibrary(const DeviceDesc& desc)
	{
		PipelineLibraryState& state{ _pipelineLibrary };
		state = {};
		if (desc.disablePipelineLibrary)
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: 無効(disablePipelineLibrary)");
			return;
		}
		state.store = desc.pipelineLibraryStore != nullptr ? desc.pipelineLibraryStore : g_defaultPipelineLibraryStore;
		if (state.store == nullptr)
		{
			return; // store が無い = 従来どおり(既定が無い普通の起動。ログも出さない)
		}
		const char8_t* const storeKind{ desc.pipelineLibraryStore != nullptr ? u8"明示" : u8"プロセス既定" };

		D3D12_FEATURE_DATA_SHADER_CACHE cacheSupport{};
		if (FAILED(_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &cacheSupport, sizeof(cacheSupport)))
			|| (cacheSupport.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY) == 0)
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: このデバイスは ID3D12PipelineLibrary に非対応。保存・再利用しない");
			state.store = nullptr;
			return;
		}

		// 名前に混ぜる塩: グローバルルートシグネチャ(PSO の一部だが記述に無い)と、デバイスの検証フラグ
		// (GBV の派生物が検証なしのデバイスへ混ざらないよう保守的に分ける。混ざるかは未確認)。
		{
			PipelineDescHash salt{};
			salt = salt.Combined(Span<const std::byte>{ _globalRootSignatureBlob.GetData(), _globalRootSignatureBlob.Num() });
			D3D12_DEVICE_FLAGS deviceFlags{ D3D12_DEVICE_FLAG_NONE };
			TRefCountPtr<ID3D12DeviceConfiguration> configuration{};
			if (SUCCEEDED(_device->QueryInterface(IID_PPV_ARGS(configuration.GetInitAddress()))))
			{
				deviceFlags = configuration->GetDesc().Flags;
			}
			salt = salt.Combined(static_cast<uint64_t>(deviceFlags));
			state.nameSalt = salt.lo ^ (salt.hi * 0x9E3779B97F4A7C15ull);
		}

		// store の bytes をコピーして保持し(ライブラリの寿命中有効であること)、ライブラリを作る。
		CopyBytes(state.store->GetData(), state.initialData);
		state.loadedGeneration = state.store->GetGeneration();
		HRESULT hr{ CreatePipelineLibraryFrom(*_device.Get(), Span<const std::byte>{ state.initialData.GetData(), state.initialData.Num() }, state.library) };
		if (FAILED(hr) && state.initialData.Num() != 0)
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: 保存データを使えない({Reason}。0x{Hr:08X})。空から作り直す",
				DescribePipelineLibraryError(hr), static_cast<uint32_t>(hr));
			state.initialData = {};
			hr = CreatePipelineLibraryFrom(*_device.Get(), {}, state.library);
		}
		if (FAILED(hr))
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: 作れない({Reason}。0x{Hr:08X})。保存・再利用しない",
				DescribePipelineLibraryError(hr), static_cast<uint32_t>(hr));
			state = {};
			return;
		}
		state.stats.enabled = true;
		ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: {Kind}の store から {Bytes} バイトを読んだ",
			storeKind, static_cast<uint64_t>(state.initialData.Num()));
	}

	std::wstring DeviceD3D12::MakePipelineLibraryName(const PipelineDescHash& hash) const
	{
		const PipelineDescHash salted{ hash.Combined(_pipelineLibrary.nameSalt) };
		wchar_t text[33]{};
		::swprintf_s(text, L"%016llx%016llx", static_cast<uint64_t>(salted.lo), static_cast<uint64_t>(salted.hi));
		return std::wstring{ text };
	}

	template<typename TLoad>
	bool DeviceD3D12::LoadPipelineFromLibrary(const wchar_t* name, TLoad&& loader, TRefCountPtr<ID3D12PipelineState>& outState)
	{
		if (_pipelineLibrary.library == nullptr)
		{
			return false;
		}
		// 失敗の戻り値は「名前が無い」も「同名で記述が違う」も E_INVALIDARG で区別できない → どれも通常のミスとして扱う。
		// 記述不一致の疑いは、この後の StorePipeline が同名重複で失敗したときに出す(StorePipelineToLibrary)。
		ID3D12PipelineState* raw{ nullptr };
		if (FAILED(loader(name, &raw)) || raw == nullptr)
		{
			return false;
		}
		outState = TRefCountPtr<ID3D12PipelineState>{ raw, false }; // Load は参照を 1 つ持って返す
		++_pipelineLibrary.stats.loaded;
		return true;
	}

	void DeviceD3D12::StorePipelineToLibrary(const wchar_t* name, ID3D12PipelineState* state, const char8_t* debugName)
	{
		if (_pipelineLibrary.library == nullptr || state == nullptr)
		{
			return;
		}
		const HRESULT hr{ _pipelineLibrary.library->StorePipeline(name, state) };
		if (hr == E_INVALIDARG)
		{
			// Load がミスしたのに同名が既にある = 同じ名前で記述が違う PSO(PipelineDescHash の入力漏れかハッシュ衝突)。
			ZEN_LOG(LogRhiDevice, Warning, u8"PipelineLibrary: 同じ名前で記述の違う PSO がある({Name} / {Debug})。PipelineDescHash の入力漏れを疑うこと",
				StrCast<char8_t>(name).Get(), debugName != nullptr ? debugName : u8"(無名)");
			return;
		}
		if (FAILED(hr))
		{
			return; // メモリ不足など。キャッシュに入らないだけ
		}
		_pipelineLibrary.created.push_back(PipelineLibraryState::Created{ std::wstring{ name }, TRefCountPtr<ID3D12PipelineState>{ state } });
		++_pipelineLibrary.stats.stored;
	}

	void DeviceD3D12::WriteBackPipelineLibrary()
	{
		PipelineLibraryState& state{ _pipelineLibrary };
		if (state.library == nullptr || state.store == nullptr)
		{
			return;
		}
		if (state.created.empty())
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: 当たり {Loaded} / 新規 0。store は変えない", state.stats.loaded);
			state.library = nullptr;
			return;
		}

		TArray<std::byte> serialized{};
		bool ok{ false };
		bool triedSerialize{ false }; // Serialize まで到達したか(合流先が作れなかった場合は別のログを出している)
		const bool storeUnchanged{ state.store->GetGeneration() == state.loadedGeneration };
		if (storeUnchanged)
		{
			// 自分が読んだ内容 + 新規分がこのライブラリに入っている。
			triedSerialize = true;
			ok = SerializePipelineLibrary(*state.library.Get(), serialized);
		}
		else
		{
			// 同時に生きていた別のデバイスが先に書き戻した。store の今の内容から一時ライブラリを作り、自分の新規分を足して合流させる
			// (D3D12 にライブラリ同士の merge は無い)。current は merged の寿命中有効にする。
			TArray<std::byte> current{};
			CopyBytes(state.store->GetData(), current);
			TRefCountPtr<ID3D12PipelineLibrary1> merged{};
			const HRESULT hr{ CreatePipelineLibraryFrom(*_device.Get(), Span<const std::byte>{ current.GetData(), current.Num() }, merged) };
			if (FAILED(hr))
			{
				ZEN_LOG(LogRhiDevice, Warning, u8"PipelineLibrary: 合流先の store のデータが使えない({Reason})。新規 {Stored} 本は書き戻さない",
					DescribePipelineLibraryError(hr), state.stats.stored);
			}
			else
			{
				for (const PipelineLibraryState::Created& created : state.created)
				{
					(void)merged->StorePipeline(created.name.c_str(), created.pipelineState.Get()); // 重複(相手も同じ PSO を作った)は無視
				}
				triedSerialize = true;
				ok = SerializePipelineLibrary(*merged.Get(), serialized);
			}
			merged = nullptr; // current より先に解放
		}

		if (ok)
		{
			ZEN_LOG(LogRhiDevice, Info, u8"PipelineLibrary: 当たり {Loaded} / 新規 {Stored}。store へ {Bytes} バイト書き戻す",
				state.stats.loaded, state.stats.stored, static_cast<uint64_t>(serialized.Num()));
			state.store->SetData(std::move(serialized));
		}
		else if (triedSerialize)
		{
			ZEN_LOG(LogRhiDevice, Warning, u8"PipelineLibrary: Serialize に失敗。新規 {Stored} 本は書き戻さない(store は変えない)", state.stats.stored);
		}
		state.created.clear();
		state.library = nullptr; // initialData はメンバ破棄で解放(library より後。宣言順)
	}

	//----------------------------------------------------------------------
	// パイプライン
	//----------------------------------------------------------------------

	PipelineHandle DeviceD3D12::CreateGraphicsPipeline(const GraphicsPipelineDesc& desc)
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = _globalRootSignature.Get();
		psoDesc.VS = { desc.vertexShader.data(), desc.vertexShader.size() };
		psoDesc.PS = { desc.pixelShader.data(), desc.pixelShader.size() };

		psoDesc.BlendState.AlphaToCoverageEnable = FALSE;
		psoDesc.BlendState.IndependentBlendEnable = TRUE;
		for (uint32_t i{ 0 }; i < MaxColorAttachments; ++i)
		{
			const RenderTargetBlendDesc& blend{ desc.blend[i] };
			psoDesc.BlendState.RenderTarget[i] = D3D12_RENDER_TARGET_BLEND_DESC
			{
				.BlendEnable = blend.blendEnable,
				.LogicOpEnable = FALSE,
				.SrcBlend = d3d12::ToBlend(blend.srcColor),
				.DestBlend = d3d12::ToBlend(blend.dstColor),
				.BlendOp = d3d12::ToBlendOp(blend.colorOp),
				.SrcBlendAlpha = d3d12::ToBlend(blend.srcAlpha),
				.DestBlendAlpha = d3d12::ToBlend(blend.dstAlpha),
				.BlendOpAlpha = d3d12::ToBlendOp(blend.alphaOp),
				.LogicOp = D3D12_LOGIC_OP_NOOP,
				.RenderTargetWriteMask = blend.writeMask
			};
		}

		psoDesc.SampleMask = UINT_MAX;

		psoDesc.RasterizerState = D3D12_RASTERIZER_DESC
		{
			.FillMode = desc.raster.wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID,
			.CullMode = d3d12::ToCullMode(desc.raster.cullMode),
			.FrontCounterClockwise = desc.raster.frontCounterClockwise,
			.DepthBias = desc.raster.depthBias,
			.DepthBiasClamp = desc.raster.depthBiasClamp,
			.SlopeScaledDepthBias = desc.raster.slopeScaledDepthBias,
			.DepthClipEnable = desc.raster.depthClipEnable ? TRUE : FALSE,
			.MultisampleEnable = desc.numSamples > 1,
			.AntialiasedLineEnable = FALSE,
			.ForcedSampleCount = 0,
			.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF
		};

		// ステンシルテストを使う PSO はステンシルを持つ DSV フォーマットが必須(宣言ミスは生成時に弾く)。
		ZEN_EXPECTS(!desc.depthStencil.stencilTestEnable || IsStencilFormat(desc.depthFormat));
		psoDesc.DepthStencilState = d3d12::ToDepthStencilDesc(desc.depthStencil);

		// InputLayoutは存在しない(vertex pulling)。
		psoDesc.InputLayout = { nullptr, 0 };
		psoDesc.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
		psoDesc.PrimitiveTopologyType = d3d12::ToTopologyType(desc.topology);

		psoDesc.NumRenderTargets = desc.numColorTargets;
		for (uint32_t i{ 0 }; i < desc.numColorTargets; ++i)
		{
			psoDesc.RTVFormats[i] = d3d12::ToRtvFormat(desc.colorFormats[i], desc.colorSrgb[i]);
		}
		psoDesc.DSVFormat = (desc.depthFormat != TextureFormat::Undefined)
			? d3d12::ToDsvFormat(desc.depthFormat)
			: DXGI_FORMAT_UNKNOWN;
		psoDesc.SampleDesc = { .Count = desc.numSamples, .Quality = 0 };

		// @TODO: 非同期コンパイルとPipeline Libraryによるディスクキャッシュ。
		TRefCountPtr<ID3D12PipelineState> pipelineState{};
		const std::wstring libraryName{ MakePipelineLibraryName(PipelineDescHash::Of(desc)) };
		if (!LoadPipelineFromLibrary(libraryName.c_str(),
			[&](const wchar_t* name, ID3D12PipelineState** out) { return _pipelineLibrary.library->LoadGraphicsPipeline(name, &psoDesc, IID_PPV_ARGS(out)); },
			pipelineState))
		{
			if (FAILED(_device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(pipelineState.GetInitAddress()))))
			{
				return PipelineHandle{};
			}
			StorePipelineToLibrary(libraryName.c_str(), pipelineState.Get(), desc.debugName);
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		d3d12::SetDebugObjectName(pipelineState.Get(), desc.debugName ? utf8DebugName.Get() : nullptr);

		const PipelineHandle handle{ _pipelines.Allocate() };
		PipelineSlotD3D12& slot{ _pipelines.Get(handle) };
		slot.pipelineState = std::move(pipelineState);
		slot.topology = d3d12::ToTopology(desc.topology);
		slot.kind = PipelineKind::Graphics;
		return handle;
	}

	PipelineHandle DeviceD3D12::CreateMeshPipeline(const MeshPipelineDesc& desc)
	{
		// MS/AS を含む PSO は **stream desc でしか作れない**(D3D12_GRAPHICS_PIPELINE_STATE_DESC には
		// MS/AS のスロットが無い)。ストリームは「型タグ + 値」をポインタ境界に並べただけのものなので、
		// d3dx12 ヘッダ(同梱版は新しい d3d12.h を要求する)には依存せず自前で組む。
		MeshPipelineStream stream{};
		stream.rootSignature.value = _globalRootSignature.Get();
		stream.amplificationShader.value = { desc.amplificationShader.data(), desc.amplificationShader.size() };
		stream.meshShader.value = { desc.meshShader.data(), desc.meshShader.size() };
		stream.pixelShader.value = { desc.pixelShader.data(), desc.pixelShader.size() };

		stream.blend.value.AlphaToCoverageEnable = FALSE;
		stream.blend.value.IndependentBlendEnable = TRUE;
		for (uint32_t i{ 0 }; i < MaxColorAttachments; ++i)
		{
			const RenderTargetBlendDesc& blend{ desc.blend[i] };
			stream.blend.value.RenderTarget[i] = D3D12_RENDER_TARGET_BLEND_DESC
			{
				.BlendEnable = blend.blendEnable,
				.LogicOpEnable = FALSE,
				.SrcBlend = d3d12::ToBlend(blend.srcColor),
				.DestBlend = d3d12::ToBlend(blend.dstColor),
				.BlendOp = d3d12::ToBlendOp(blend.colorOp),
				.SrcBlendAlpha = d3d12::ToBlend(blend.srcAlpha),
				.DestBlendAlpha = d3d12::ToBlend(blend.dstAlpha),
				.BlendOpAlpha = d3d12::ToBlendOp(blend.alphaOp),
				.LogicOp = D3D12_LOGIC_OP_NOOP,
				.RenderTargetWriteMask = blend.writeMask
			};
		}
		stream.sampleMask.value = UINT_MAX;

		stream.rasterizer.value = D3D12_RASTERIZER_DESC
		{
			.FillMode = desc.raster.wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID,
			.CullMode = d3d12::ToCullMode(desc.raster.cullMode),
			.FrontCounterClockwise = desc.raster.frontCounterClockwise,
			.DepthBias = desc.raster.depthBias,
			.DepthBiasClamp = desc.raster.depthBiasClamp,
			.SlopeScaledDepthBias = desc.raster.slopeScaledDepthBias,
			.DepthClipEnable = desc.raster.depthClipEnable ? TRUE : FALSE,
			.MultisampleEnable = desc.numSamples > 1,
			.AntialiasedLineEnable = FALSE,
			.ForcedSampleCount = 0,
			.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF
		};

		ZEN_EXPECTS(!desc.depthStencil.stencilTestEnable || IsStencilFormat(desc.depthFormat));
		stream.depthStencil.value = d3d12::ToDepthStencilDesc(desc.depthStencil);

		stream.rtvFormats.value.NumRenderTargets = desc.numColorTargets;
		for (uint32_t i{ 0 }; i < desc.numColorTargets; ++i)
		{
			stream.rtvFormats.value.RTFormats[i] = d3d12::ToRtvFormat(desc.colorFormats[i], desc.colorSrgb[i]);
		}
		stream.dsvFormat.value = (desc.depthFormat != TextureFormat::Undefined)
			? d3d12::ToDsvFormat(desc.depthFormat)
			: DXGI_FORMAT_UNKNOWN;
		stream.sampleDesc.value = DXGI_SAMPLE_DESC{ .Count = desc.numSamples, .Quality = 0 };
		stream.topology.value = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; // メッシュシェーダの outputtopology("triangle") と一致させる(線は未対応)

		// AS を使わないときは AS サブオブジェクトをストリームに置かない(空のバイトコードを置くと、ID3D12PipelineLibrary::LoadPipeline が
		// 保存時の記述と一致しないと判定して当たらない。ストリームは「型タグ + 値」の列なので、AS の分だけ抜いて詰める)。
		alignas(void*) std::byte streamBytes[sizeof(MeshPipelineStream)]{};
		size_t streamSize{ 0 };
		{
			const auto* const source{ reinterpret_cast<const std::byte*>(&stream) };
			const size_t asOffset{ offsetof(MeshPipelineStream, amplificationShader) };
			const size_t msOffset{ offsetof(MeshPipelineStream, meshShader) };
			std::memcpy(streamBytes, source, asOffset);
			streamSize = asOffset;
			if (!desc.amplificationShader.empty())
			{
				std::memcpy(streamBytes + streamSize, source + asOffset, msOffset - asOffset);
				streamSize += msOffset - asOffset;
			}
			std::memcpy(streamBytes + streamSize, source + msOffset, sizeof(MeshPipelineStream) - msOffset);
			streamSize += sizeof(MeshPipelineStream) - msOffset;
		}
		const D3D12_PIPELINE_STATE_STREAM_DESC streamDesc
		{
			.SizeInBytes = streamSize,
			.pPipelineStateSubobjectStream = streamBytes
		};
		TRefCountPtr<ID3D12PipelineState> pipelineState{};
		const std::wstring libraryName{ MakePipelineLibraryName(PipelineDescHash::Of(desc)) };
		if (!LoadPipelineFromLibrary(libraryName.c_str(),
			[&](const wchar_t* name, ID3D12PipelineState** out) { return _pipelineLibrary.library->LoadPipeline(name, &streamDesc, IID_PPV_ARGS(out)); },
			pipelineState))
		{
			if (FAILED(_device->CreatePipelineState(&streamDesc, IID_PPV_ARGS(pipelineState.GetInitAddress()))))
			{
				return PipelineHandle{};
			}
			StorePipelineToLibrary(libraryName.c_str(), pipelineState.Get(), desc.debugName);
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		d3d12::SetDebugObjectName(pipelineState.Get(), desc.debugName ? utf8DebugName.Get() : nullptr);

		const PipelineHandle handle{ _pipelines.Allocate() };
		PipelineSlotD3D12& slot{ _pipelines.Get(handle) };
		slot.pipelineState = std::move(pipelineState);
		slot.kind = PipelineKind::Mesh;
		return handle;
	}

	PipelineHandle DeviceD3D12::CreateComputePipeline(const ComputePipelineDesc& desc)
	{
		const D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc
		{
			.pRootSignature = _globalRootSignature.Get(),
			.CS = { desc.computeShader.data(), desc.computeShader.size() },
			.NodeMask = 0,
			.CachedPSO = {},
			.Flags = D3D12_PIPELINE_STATE_FLAG_NONE
		};

		TRefCountPtr<ID3D12PipelineState> pipelineState{};
		const std::wstring libraryName{ MakePipelineLibraryName(PipelineDescHash::Of(desc)) };
		if (!LoadPipelineFromLibrary(libraryName.c_str(),
			[&](const wchar_t* name, ID3D12PipelineState** out) { return _pipelineLibrary.library->LoadComputePipeline(name, &psoDesc, IID_PPV_ARGS(out)); },
			pipelineState))
		{
			if (FAILED(_device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(pipelineState.GetInitAddress()))))
			{
				return PipelineHandle{};
			}
			StorePipelineToLibrary(libraryName.c_str(), pipelineState.Get(), desc.debugName);
		}
		const TStringCast<char8_t> utf8DebugName{ StrCast<char8_t>(desc.debugName) };
		d3d12::SetDebugObjectName(pipelineState.Get(), desc.debugName ? utf8DebugName.Get() : nullptr);

		const PipelineHandle handle{ _pipelines.Allocate() };
		PipelineSlotD3D12& slot{ _pipelines.Get(handle) };
		slot.pipelineState = std::move(pipelineState);
		slot.kind = PipelineKind::Compute;
		return handle;
	}

	void DeviceD3D12::DestroyPipeline(PipelineHandle handle)
	{
		PipelineSlotD3D12& slot{ _pipelines.Get(handle) };
		DeferObject(std::move(slot.pipelineState));
		_pipelines.Free(handle);
	}

	//----------------------------------------------------------------------
	// 動的サンプラ
	//----------------------------------------------------------------------

	SamplerHandle DeviceD3D12::CreateSampler(const SamplerDesc& desc)
	{
		AssertResourceOwnerThread();
		ZEN_EXPECTS(desc.maxAnisotropy <= 16);
		ZEN_EXPECTS(desc.minLod <= desc.maxLod);

		if (!_bindlessSamplers.HasFreeSlot())
		{
			return SamplerHandle{}; // BindlessSamplerCapacity 超過。呼び出し側で共有/再利用すること
		}
		const uint32_t index{ _bindlessSamplers.AllocateIndex() };
		const D3D12_SAMPLER_DESC d3d12Desc{ d3d12::ToSamplerDesc(desc) };
		_device->CreateSampler(&d3d12Desc, _bindlessSamplers.GetCpuHandle(index));

		const SamplerHandle handle{ _samplers.Allocate() };
		SamplerSlotD3D12& slot{ _samplers.Get(handle) };
		slot.desc = desc;
		slot.desc.debugName = nullptr; // 呼び出し側の文字列寿命に依存しない
		slot.index = index;
		return handle;
	}

	void DeviceD3D12::DestroySampler(SamplerHandle handle)
	{
		AssertResourceOwnerThread();
		SamplerSlotD3D12& slot{ _samplers.Get(handle) };
		DeferSamplerIndex(slot.index);
		_samplers.Free(handle);
	}

	void DeviceD3D12::DeferUntilRetired(GpuRetireCallback callback)
	{
		AssertResourceOwnerThread();
		if (!callback)
		{
			return;
		}
		_deferredCallbacks.Push(CaptureRetireFences(), std::move(callback));
	}

	//----------------------------------------------------------------------
	// レイトレース加速構造(BLAS/TLAS)
	//----------------------------------------------------------------------

	namespace
	{
		/**
		* 加速構造用の GPU バッファ(D3D12MA 確保)。結果バッファは加速構造専用フラグ(+UAV)、
		* スクラッチは UAV のみ。enhanced barriers 環境なのでレイアウトは持たない。
		*/
		[[nodiscard]] bool CreateAccelStructBuffer(
			D3D12MA::Allocator& allocator, uint64_t sizeInBytes, bool isResult, const char8_t* debugName,
			TRefCountPtr<D3D12MA::Allocation>& outAllocation, TRefCountPtr<ID3D12Resource>& outResource)
		{
			const D3D12_RESOURCE_DESC1 resourceDesc
			{
				.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
				.Alignment = 0,
				.Width = sizeInBytes,
				.Height = 1,
				.DepthOrArraySize = 1,
				.MipLevels = 1,
				.Format = DXGI_FORMAT_UNKNOWN,
				.SampleDesc = {.Count = 1, .Quality = 0 },
				.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
				.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
					| (isResult ? D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE : D3D12_RESOURCE_FLAG_NONE),
				.SamplerFeedbackMipRegion = {}
			};
			return SUCCEEDED(AllocateResource(
				allocator, D3D12_HEAP_TYPE_DEFAULT, resourceDesc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, debugName,
				outAllocation, outResource));
		}
	}

	AccelStructHandle DeviceD3D12::CreateBlas(const BlasDesc& desc)
	{
		if (!_supportsRayTracing || desc.geometryCount == 0 || desc.geometries == nullptr)
		{
			return {};
		}

		// ジオメトリの GPU VA を生成時に解決して保持する(ビルド時は焼き直すだけ)。
		std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{};
		geometries.reserve(desc.geometryCount);
		for (uint32_t i{ 0 }; i < desc.geometryCount; ++i)
		{
			const BlasTriangleGeometry& g{ desc.geometries[i] };
			D3D12_RAYTRACING_GEOMETRY_DESC d{};
			d.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
			d.Flags = g.opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
			d.Triangles.Transform3x4 = 0;
			d.Triangles.IndexFormat = g.indexBuffer.IsValid()
				? (g.uint16Indices ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT) : DXGI_FORMAT_UNKNOWN;
			// 量子化頂点は R16G16B16A16_SNORM 直読み(DXR 基本仕様のサポート形式。w は無視)。
			// 復元(bias+scale)は TLAS インスタンス変換に合成される。従来は float3 position(先頭 12B)。
			d.Triangles.VertexFormat = g.snorm16Positions ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R32G32B32_FLOAT;
			d.Triangles.IndexCount = g.indexBuffer.IsValid() ? g.indexCount : 0;
			d.Triangles.VertexCount = g.vertexCount;
			d.Triangles.IndexBuffer = g.indexBuffer.IsValid() ? GetGpuAddress(g.indexBuffer, g.indexOffsetBytes) : 0;
			d.Triangles.VertexBuffer = { GetGpuAddress(g.vertexBuffer, g.vertexOffsetBytes), g.vertexStrideBytes };
			geometries.push_back(d);
		}

		ZEN_EXPECTS_MSG(!(desc.allowUpdate && desc.allowCompaction), u8"allowUpdate と allowCompaction は併用しない");
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
		inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		inputs.Flags = d3d12::BlasBuildFlags(desc.allowUpdate, desc.allowCompaction);
		inputs.NumDescs = desc.geometryCount;
		inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		inputs.pGeometryDescs = geometries.data();

		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
		_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
		if (prebuild.ResultDataMaxSizeInBytes == 0)
		{
			return {};
		}

		TRefCountPtr<D3D12MA::Allocation> resultAllocation{};
		TRefCountPtr<ID3D12Resource> result{};
		TRefCountPtr<D3D12MA::Allocation> scratchAllocation{};
		TRefCountPtr<ID3D12Resource> scratch{};
		if (!CreateAccelStructBuffer(*_allocator.Get(), prebuild.ResultDataMaxSizeInBytes, true, desc.debugName, resultAllocation, result)
			// 更新可能な BLAS は同じ scratch を更新にも使う(更新用の大きさも満たす)。
			|| !CreateAccelStructBuffer(*_allocator.Get(),
				desc.allowUpdate ? (std::max)(prebuild.ScratchDataSizeInBytes, prebuild.UpdateScratchDataSizeInBytes) : prebuild.ScratchDataSizeInBytes,
				false, u8"BlasScratch", scratchAllocation, scratch))
		{
			return {};
		}

		const AccelStructHandle handle{ _accelStructs.Allocate() };
		AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };
		slot.resultVa = result->GetGPUVirtualAddress();
		slot.scratchVa = scratch->GetGPUVirtualAddress();
		slot.result = std::move(result);
		slot.scratch = std::move(scratch);
		slot.resultAllocation = std::move(resultAllocation);
		slot.scratchAllocation = std::move(scratchAllocation);
		slot.geometries = std::move(geometries);
		slot.maxInstances = 0;
		slot.isTlas = false;
		slot.allowUpdate = desc.allowUpdate;
		slot.resultSizeBytes = prebuild.ResultDataMaxSizeInBytes;
		// クエリ領域が尽きたらコンパクションしない(BLAS 自体は使える)。
		slot.compactionQuery = desc.allowCompaction ? AllocateCompactionQuery() : 0xFFFFFFFFu;
		slot.srvIndex = InvalidBindlessIndex;
		return handle;
	}

	AccelStructHandle DeviceD3D12::CreateTlas(const TlasDesc& desc)
	{
		if (!_supportsRayTracing || desc.maxInstances == 0)
		{
			return {};
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
		inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
		inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		inputs.NumDescs = desc.maxInstances;
		inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		inputs.InstanceDescs = 0; // プレビルドは件数のみ参照する

		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
		_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
		if (prebuild.ResultDataMaxSizeInBytes == 0)
		{
			return {};
		}

		TRefCountPtr<D3D12MA::Allocation> resultAllocation{};
		TRefCountPtr<ID3D12Resource> result{};
		TRefCountPtr<D3D12MA::Allocation> scratchAllocation{};
		TRefCountPtr<ID3D12Resource> scratch{};
		if (!CreateAccelStructBuffer(*_allocator.Get(), prebuild.ResultDataMaxSizeInBytes, true, desc.debugName, resultAllocation, result)
			|| !CreateAccelStructBuffer(*_allocator.Get(), prebuild.ScratchDataSizeInBytes, false, u8"TlasScratch", scratchAllocation, scratch))
		{
			return {};
		}

		const AccelStructHandle handle{ _accelStructs.Allocate() };
		AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };
		slot.resultVa = result->GetGPUVirtualAddress();
		slot.scratchVa = scratch->GetGPUVirtualAddress();
		slot.result = std::move(result);
		slot.scratch = std::move(scratch);
		slot.resultAllocation = std::move(resultAllocation);
		slot.scratchAllocation = std::move(scratchAllocation);
		slot.maxInstances = desc.maxInstances;
		slot.isTlas = true;

		// TLAS の bindless SRV(加速構造ビューは resource=nullptr で VA を直接指す)。
		const D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc
		{
			.Format = DXGI_FORMAT_UNKNOWN,
			.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE,
			.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
			.RaytracingAccelerationStructure = {.Location = slot.resultVa }
		};
		slot.srvIndex = _bindlessResources.AllocateIndex();
		_device->CreateShaderResourceView(nullptr, &srvDesc, _bindlessResources.GetCpuHandle(slot.srvIndex));
		return handle;
	}

	bool DeviceD3D12::EnsureCompactionQueries()
	{
		if (_compactionQuery != nullptr)
		{
			return true;
		}
		const uint64_t sizeInBytes{ static_cast<uint64_t>(kMaxCompactionQueries) * sizeof(uint64_t) };
		const D3D12_RESOURCE_DESC1 desc
		{
			.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
			.Alignment = 0,
			.Width = sizeInBytes,
			.Height = 1,
			.DepthOrArraySize = 1,
			.MipLevels = 1,
			.Format = DXGI_FORMAT_UNKNOWN,
			.SampleDesc = {.Count = 1, .Quality = 0 },
			.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
			.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			.SamplerFeedbackMipRegion = {}
		};
		D3D12_RESOURCE_DESC1 readbackDesc{ desc };
		readbackDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
		if (FAILED(AllocateResource(*_allocator.Get(), D3D12_HEAP_TYPE_DEFAULT, desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr,
				u8"BlasCompactionQuery", _compactionQueryAllocation, _compactionQuery))
			|| FAILED(AllocateResource(*_allocator.Get(), D3D12_HEAP_TYPE_READBACK, readbackDesc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr,
				u8"BlasCompactionReadback", _compactionReadbackAllocation, _compactionReadback)))
		{
			_compactionQuery = nullptr;
			_compactionReadback = nullptr;
			return false;
		}
		void* mapped{ nullptr };
		_compactionReadback->Map(0, nullptr, &mapped);
		_compactionReadbackData = static_cast<volatile uint32_t*>(mapped);
		return true;
	}

	uint32_t DeviceD3D12::AllocateCompactionQuery()
	{
		if (!EnsureCompactionQueries())
		{
			return 0xFFFFFFFFu;
		}
		uint32_t query{ 0xFFFFFFFFu };
		if (!_freeCompactionQueries.empty())
		{
			query = _freeCompactionQueries.back();
			_freeCompactionQueries.pop_back();
		}
		else if (_nextCompactionQuery < kMaxCompactionQueries)
		{
			query = _nextCompactionQuery++;
		}
		else
		{
			if (!_compactionQueriesExhaustedLogged)
			{
				_compactionQueriesExhaustedLogged = true;
				ZEN_LOG(LogRhiMemory, Warning, u8"BLAS のコンパクション用クエリ({Count} 件)が尽きた。以後の BLAS は詰め直さない", kMaxCompactionQueries);
			}
			return 0xFFFFFFFFu;
		}
		// 前の持ち主の値が残らないよう 0(= 未確定)にしておく。GPU はまだこの番号へ書いていない(解放は GPU 完了後)。
		_compactionReadbackData[query * 2 + 0] = 0;
		_compactionReadbackData[query * 2 + 1] = 0;
		return query;
	}

	GpuVirtualAddress DeviceD3D12::GetCompactionQueryAddress(const uint32_t query) const
	{
		return _compactionQuery->GetGPUVirtualAddress() + static_cast<uint64_t>(query) * sizeof(uint64_t);
	}

	uint64_t DeviceD3D12::GetBlasCompactedSize(const AccelStructHandle handle) const
	{
		const AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };
		if (slot.compactionQuery == 0xFFFFFFFFu || _compactionReadbackData == nullptr)
		{
			return 0;
		}
		// GPU のコピーは 8 バイトを一度に書く。下位 → 上位の順に読み、下位が 0 なら未確定(BLAS のサイズが 0 になることは無い)。
		const uint32_t low{ _compactionReadbackData[slot.compactionQuery * 2 + 0] };
		const uint32_t high{ _compactionReadbackData[slot.compactionQuery * 2 + 1] };
		return (static_cast<uint64_t>(high) << 32) | low;
	}

	AccelStructHandle DeviceD3D12::CreateCompactedBlas(const AccelStructHandle source, const char8_t* debugName)
	{
		const uint64_t compactedSize{ GetBlasCompactedSize(source) };
		if (compactedSize == 0)
		{
			return {};
		}
		TRefCountPtr<D3D12MA::Allocation> resultAllocation{};
		TRefCountPtr<ID3D12Resource> result{};
		if (!CreateAccelStructBuffer(*_allocator.Get(), compactedSize, true, debugName != nullptr ? debugName : u8"CompactedBlas",
			resultAllocation, result))
		{
			return {};
		}
		const AccelStructHandle handle{ _accelStructs.Allocate() };
		AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };
		const AccelStructSlotD3D12& sourceSlot{ _accelStructs.Get(source) };
		slot.resultVa = result->GetGPUVirtualAddress();
		slot.scratchVa = 0; // 作り直し・更新はできない(BuildBlas / UpdateBlas が assert)
		slot.result = std::move(result);
		slot.resultAllocation = std::move(resultAllocation);
		slot.geometries = sourceSlot.geometries;
		slot.maxInstances = 0;
		slot.isTlas = false;
		slot.allowUpdate = false;
		slot.compactionQuery = 0xFFFFFFFFu;
		slot.resultSizeBytes = compactedSize;
		slot.srvIndex = InvalidBindlessIndex;
		return handle;
	}

	void DeviceD3D12::ReleaseAccelStructScratch(const AccelStructHandle handle)
	{
		if (!_accelStructs.IsValid(handle))
		{
			return;
		}
		AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };
		if (slot.scratch == nullptr)
		{
			return;
		}
		DeferObject(std::move(slot.scratch), std::move(slot.scratchAllocation));
		slot.scratchVa = 0;
	}

	void DeviceD3D12::DestroyAccelStruct(AccelStructHandle handle)
	{
		AccelStructSlotD3D12& slot{ _accelStructs.Get(handle) };

		DeferObject(std::move(slot.result), std::move(slot.resultAllocation));
		if (slot.srvIndex != InvalidBindlessIndex)
		{
			DeferBindlessIndex(slot.srvIndex);
		}
		DeferObject(std::move(slot.scratch), std::move(slot.scratchAllocation));
		if (slot.compactionQuery != 0xFFFFFFFFu)
		{
			// GPU がまだこの番号へ書きうるので、投入済みの作業が終わってから返す。
			DeferUntilRetired([this, query = slot.compactionQuery]() { _freeCompactionQueries.push_back(query); });
		}

		_accelStructs.Free(handle);
	}

	//----------------------------------------------------------------------
	// 遅延破棄
	//----------------------------------------------------------------------

	RetireFences DeviceD3D12::CaptureRetireFences() const
	{
		RetireFences fences{};
		for (uint8_t i{ 0 }; i < kNumQueues; ++i)
		{
			// 開いている(未提出の)コンテキストがあるキューは、その提出が受け取る次の Signal 値まで延ばす。
			// 無ければ「現時点までに投入済みの GPU 作業」の完了で回収できる。
			fences.values[i] = _openContextCount[i] != 0
				? _queues[i]->GetNextFenceValue()
				: _queues[i]->GetLastSubmittedFenceValue();
		}
		return fences;
	}

	bool DeviceD3D12::IsRetired(const RetireFences& fences)
	{
		for (uint8_t i{ 0 }; i < kNumQueues; ++i)
		{
			if (!_queues[i]->IsFenceComplete(fences.values[i]))
			{
				return false;
			}
		}
		return true;
	}

	void DeviceD3D12::DeferObject(TRefCountPtr<IUnknown>&& object, TRefCountPtr<D3D12MA::Allocation>&& allocation)
	{
		if (!object && !allocation)
		{
			return;
		}
		DeferredItem item{};
		item.fences = CaptureRetireFences();
		item.kind = DeferredItem::Kind::Object;
		item.object = std::move(object);
		item.allocation = std::move(allocation);
		_deferredItems.Push(std::move(item));
	}

	void DeviceD3D12::DeferBindlessIndex(uint32_t index)
	{
		DeferredItem item{};
		item.fences = CaptureRetireFences();
		item.kind = DeferredItem::Kind::BindlessIndex;
		item.index = index;
		_deferredItems.Push(std::move(item));
	}

	void DeviceD3D12::DeferSamplerIndex(uint32_t index)
	{
		DeferredItem item{};
		item.fences = CaptureRetireFences();
		item.kind = DeferredItem::Kind::SamplerIndex;
		item.index = index;
		_deferredItems.Push(std::move(item));
	}

	void DeviceD3D12::DeferRtv(const CpuDescriptor& descriptor)
	{
		DeferredItem item{};
		item.fences = CaptureRetireFences();
		item.kind = DeferredItem::Kind::Rtv;
		item.descriptor = descriptor;
		_deferredItems.Push(std::move(item));
	}

	void DeviceD3D12::DeferDsv(const CpuDescriptor& descriptor)
	{
		DeferredItem item{};
		item.fences = CaptureRetireFences();
		item.kind = DeferredItem::Kind::Dsv;
		item.descriptor = descriptor;
		_deferredItems.Push(std::move(item));
	}

	void DeviceD3D12::ProcessDeferredReleases()
	{
		const auto isRetired = [this](const RetireFences& fences) { return IsRetired(fences); };

		// 資源項目: D3D12 固有の解放(記述子返却 / COM Release)。
		_deferredItems.Drain(isRetired, [this](DeferredItem&& item)
			{
				switch (item.kind)
				{
				case DeferredItem::Kind::BindlessIndex:
					_bindlessResources.FreeIndex(item.index);
					break;
				case DeferredItem::Kind::SamplerIndex:
					_bindlessSamplers.FreeIndex(item.index);
					break;
				case DeferredItem::Kind::Rtv:
					_rtvAllocator.Free(item.descriptor);
					break;
				case DeferredItem::Kind::Dsv:
					_dsvAllocator.Free(item.descriptor);
					break;
				case DeferredItem::Kind::Object:
				default:
					// D3D12MA の Allocation は Resource より後に解放する。
					item.object = nullptr;
					item.allocation = nullptr;
					break;
				}
			});

		// RHI 外の後始末(バックエンド共通の器)。
		_deferredCallbacks.Drain(isRetired);
	}

	//----------------------------------------------------------------------
	// コマンド・同期
	//----------------------------------------------------------------------

	CommandContextD3D12* DeviceD3D12::AcquireContext(CommandQueueType queueType)
	{
		std::vector<CommandContextD3D12*>& pool{ _availableContexts[static_cast<uint8_t>(queueType)] };

		CommandContextD3D12* context{ nullptr };
		if (!pool.empty())
		{
			context = pool.back();
			pool.pop_back();
		}
		else
		{
			context = _allContexts.emplace_back(std::make_unique<CommandContextD3D12>(*this, queueType)).get();
		}

		context->Open(GetQueue(queueType).RentAllocator());
		++_openContextCount[static_cast<uint8_t>(queueType)];
		return context;
	}

	void DeviceD3D12::ReturnContext(CommandContextD3D12* context)
	{
		const uint8_t queue{ static_cast<uint8_t>(context->GetQueueType()) };
		ZEN_ASSERT(_openContextCount[queue] > 0);
		--_openContextCount[queue];
		_availableContexts[queue].push_back(context);
	}

	bool DeviceD3D12::IsComplete(SyncPoint syncPoint)
	{
		return GetQueue(syncPoint.queue).IsFenceComplete(syncPoint.fenceValue);
	}

	void DeviceD3D12::WaitCpu(SyncPoint syncPoint)
	{
		GetQueue(syncPoint.queue).WaitForFenceValueOnCpu(syncPoint.fenceValue);
	}

	void DeviceD3D12::WaitIdle()
	{
		for (uint8_t i{ 0 }; i < NumQueues; ++i)
		{
			_queues[i]->WaitIdle();
		}
		ProcessDeferredReleases();
	}

	void DeviceD3D12::ClearValidationMessages()
	{
#if ZEN_BUILD_DEBUG
		TRefCountPtr<ID3D12InfoQueue> infoQueue{};
		if (_device && SUCCEEDED(_device->QueryInterface(infoQueue.GetInitAddress())))
		{
			infoQueue->ClearStoredMessages();
		}
#endif
	}

	std::vector<String> DeviceD3D12::DrainValidationMessages()
	{
		std::vector<String> messages{};
#if ZEN_BUILD_DEBUG
		TRefCountPtr<ID3D12InfoQueue> infoQueue{};
		if (!_device || FAILED(_device->QueryInterface(infoQueue.GetInitAddress())))
		{
			return messages;
		}

		const UINT64 messageCount{ infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter() };
		for (UINT64 i{ 0 }; i < messageCount; ++i)
		{
			SIZE_T messageSize{};
			if (FAILED(infoQueue->GetMessage(i, nullptr, &messageSize)) || messageSize == 0)
			{
				continue;
			}

			std::vector<std::byte> storage(messageSize);
			D3D12_MESSAGE* message{ reinterpret_cast<D3D12_MESSAGE*>(storage.data()) };
			if (FAILED(infoQueue->GetMessage(i, message, &messageSize)))
			{
				continue;
			}

			const bool failSeverity{
				message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION
				|| message->Severity == D3D12_MESSAGE_SEVERITY_ERROR
				|| message->Severity == D3D12_MESSAGE_SEVERITY_WARNING };
			if (!failSeverity)
			{
				continue;
			}

			const char8_t* severity{ u8"UNKNOWN" };
			switch (message->Severity)
			{
			case D3D12_MESSAGE_SEVERITY_CORRUPTION: severity = u8"CORRUPTION"; break;
			case D3D12_MESSAGE_SEVERITY_ERROR: severity = u8"ERROR"; break;
			case D3D12_MESSAGE_SEVERITY_WARNING: severity = u8"WARNING"; break;
			default: break;
			}

			String text{};
			text += u8"[D3D12 ";
			text += severity;
			text += u8"] id=";

			char idBuffer[32]{};
			std::snprintf(idBuffer, sizeof(idBuffer), "%d", static_cast<int>(message->ID));
			text += AsUtf8(idBuffer);
			text += u8" ";
			text += AsUtf8(message->pDescription ? message->pDescription : "");
			messages.emplace_back(std::move(text));
		}

		infoQueue->ClearStoredMessages();
#endif
		return messages;
	}

	std::unique_ptr<SwapChainD3D12> DeviceD3D12::CreateSwapChain(const SwapChainDesc& desc)
	{
		std::unique_ptr<SwapChainD3D12> swapChain{ std::make_unique<SwapChainD3D12>(*this, desc) };
		if (swapChain->Init() != ResultCode::Success)
		{
			return nullptr;
		}
		return swapChain;
	}

	//----------------------------------------------------------------------
	// デバイス生成
	//----------------------------------------------------------------------

	static std::unique_ptr<Device> CreateDeviceD3D12(const DeviceDesc& desc);

	namespace
	{
		/**
		* コマンドラインに --require-gpu があるとき「デバイスが作れない」を失敗として扱う。
		* GPU テストは無 GPU 環境(CI)向けにデバイス生成失敗で SKIP するので、GPU のある検証機でも配置やドライバが
		* 壊れると黙って全部 SKIP = 緑になる。検証機(Verify.ps1 が既定でテスト exe へ渡す)ではここで理由付きで止める。
		* 環境変数ではなく引数にしている(起動のコマンド行に残る。AGENTS.md §7)。
		*/
		[[nodiscard]] bool IsGpuRequired() noexcept
		{
			return PlatformMisc::FindCommandLineOption(L"--require-gpu", nullptr, 0); // presubmit-allow(cpp-no-raw-command-line): exe の入口が引数の解析を呼び忘れても効かせる(呼び忘れで黙って SKIP に戻さない)
		}
	}

	std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc)
	{
		std::unique_ptr<Device> device{ CreateDeviceD3D12(desc) };
		if (!device && IsGpuRequired())
		{
			// よくある原因は exe 隣の Agility SDK(D3D12\D3D12Core.dll)の欠落: EXE が D3D12SDKVersion を宣言していると
			// inbox へフォールバックせずデバイス生成が失敗する(ModuleManager.h の ZEN_IMPLEMENT_D3D12_AGILITY_EXPORTS)。
			wchar_t exePath[MAX_PATH]{};
			const DWORD exeLength{ ::GetModuleFileNameW(nullptr, exePath, MAX_PATH) };
			std::wstring agilityPath{ exePath, exeLength };
			agilityPath.erase(agilityPath.find_last_of(L'\\') + 1);
			agilityPath += L"D3D12\\D3D12Core.dll";
			const bool agilityPresent{ ::GetFileAttributesW(agilityPath.c_str()) != INVALID_FILE_ATTRIBUTES };
			ZEN_CHECK_MSG(device != nullptr,
				u8"--require-gpu なのに RHI デバイスを作れない(exe 隣の D3D12\\D3D12Core.dll: %s)。"
				u8"Agility SDK の配置・GPU ドライバ・機能フロア(SM6.6/EnhancedBarriers/MeshShader)を確認すること。",
				reinterpret_cast<const char*>(agilityPresent ? u8"あり" : u8"なし"));
		}
		return device;
	}

	static std::unique_ptr<Device> CreateDeviceD3D12(const DeviceDesc& desc)
	{
		// GPUプロファイラのバックエンドは呼び出し側(EngineLoop)が --attachPIX 等のコマンドラインから決めてdescで渡す。
		// ここで行うのはPIX固有の起動時検出だけ:
		//   - PIXから起動された場合は WinPixGpuCapturer が既にロード済み → PIX として扱う(自動検出)。
		//   - PIX選択時(--attachPIX または上記自動検出)は GPUキャプチャDLLをデバイス生成より前にロードする。
		// 環境変数トリガー(旧 ZEN_PIX_ATTACH)は廃止。アタッチは --attachPIX か PIX からの起動で行う。
		DeviceDesc effectiveDesc{ desc };
#if defined(USE_PIX)
		{
			const bool pixAlreadyLoaded{ ::GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr };
			if (pixAlreadyLoaded)
			{
				effectiveDesc.gpuProfilerBackend = GpuProfilerBackend::Pix; // PIXから起動 = PIX優先(自動検出)。
			}

			// 常時ロードにしないのは、キャプチャレイヤーが内部リソース起因のデバッグレイヤー警告や
			// オーバーレイ表示を出すため(PIXから起動する場合はPIX側が注入するので不要)。
			if (effectiveDesc.gpuProfilerBackend == GpuProfilerBackend::Pix && !pixAlreadyLoaded)
			{
				PIXLoadLatestWinPixGpuCapturerLibrary();
			}
		}
#endif

		// Debug ビルドでは検証(デバッグレイヤ / GPU-based validation)と DRED をデバイスファクトリ(ID3D12DeviceFactory)に
		// 設定し、そのファクトリで作るデバイスだけに効かせる。D3D12GetDebugInterface 経由の設定はプロセス全体に残る
		// (EnableDebugLayer は取り消せず、GBV の指定も後のデバイスへ引き継がれる)ため、同じプロセスで後から
		// ValidationLevel::Disabled で作ったデバイスにも GBV が掛かり数倍遅くなる(デバイスを作り直すテスト exe で起きる)。
		// PIX 選択時(キャプチャ層はグローバルな生成経路が前提)と、ファクトリを取れないランタイムでは従来のグローバル設定に戻す。
		TRefCountPtr<ID3D12DeviceFactory> deviceFactory{};
#if ZEN_BUILD_DEBUG
		if (effectiveDesc.gpuProfilerBackend != GpuProfilerBackend::Pix)
		{
			if (SUCCEEDED(::D3D12GetInterface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(deviceFactory.GetInitAddress()))))
			{
				// 新しいデバイスをシングルトンにしない = 検証設定の違うデバイスを同じプロセスで独立に作れる。
				deviceFactory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON);
			}
			else
			{
				deviceFactory = nullptr;
				ZEN_LOG(LogRhiDevice, Warning,
					u8"ID3D12DeviceFactory を取得できない。検証設定をプロセス全体に掛ける(後から作る検証なしのデバイスにも残る)");
			}
		}
#endif

#if ZEN_BUILD_DEBUG || ZEN_BUILD_PROFILE
		const auto getDebugInterface = [&deviceFactory](REFCLSID clsid, REFIID iid, void** ppv) -> HRESULT
		{
			return deviceFactory != nullptr ? deviceFactory->GetConfigurationInterface(clsid, iid, ppv) : ::D3D12GetDebugInterface(iid, ppv);
		};

		// DRED(Device Removed Extended Data)を有効化する。デバイス生成より前に行う必要がある。
		// デバイスロスト時に「どのコマンドリストがどこまで実行したか」「どのVAでフォルトしたか」を
		// 取得できるようになる(CheckDeviceRemovedでレポートされる)。
		{
			TRefCountPtr<ID3D12DeviceRemovedExtendedDataSettings1> dredSettings{};
			if (SUCCEEDED(getDebugInterface(CLSID_D3D12DeviceRemovedExtendedData, IID_PPV_ARGS(dredSettings.GetInitAddress()))))
			{
				dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
				// PIXイベント(=RenderGraphのパス名)をブレッドクラムの文脈として記録する。
				dredSettings->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
			}
		}
#endif

#if ZEN_BUILD_DEBUG
		if (desc.validationLevel != ValidationLevel::Disabled)
		{
			TRefCountPtr<ID3D12Debug> debugController{};
			if (SUCCEEDED(getDebugInterface(CLSID_D3D12Debug, IID_PPV_ARGS(debugController.GetInitAddress()))))
			{
				debugController->EnableDebugLayer();
				if (desc.validationLevel == ValidationLevel::Full)
				{
					TRefCountPtr<ID3D12Debug1> debugController1{};
					if (SUCCEEDED(debugController->QueryInterface(IID_PPV_ARGS(debugController1.GetInitAddress()))))
					{
						debugController1->SetEnableGPUBasedValidation(true);
					}
				}
			}
		}
#endif

		UINT factoryFlags{ 0 };
#if ZEN_BUILD_DEBUG
		if (desc.validationLevel != ValidationLevel::Disabled)
		{
			factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
		}
#endif

		TRefCountPtr<IDXGIFactory6> factory{};
		if (FAILED(::CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(factory.GetInitAddress()))))
		{
			return nullptr;
		}

		// 高性能なものを優先してアダプタを列挙し、機能フロアを満たす最初のデバイスを採用する。
		TRefCountPtr<IDXGIAdapter1> dxgiAdapter{};
		for (UINT adapterIndex{ 0 }; SUCCEEDED(factory->EnumAdapterByGpuPreference(
			adapterIndex,
			DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
			IID_PPV_ARGS(dxgiAdapter.GetInitAddress())));
			++adapterIndex)
		{
			DXGI_ADAPTER_DESC1 adapterDesc{};
			dxgiAdapter->GetDesc1(&adapterDesc);
			if (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}

			TRefCountPtr<IDXGIAdapter3> adapter3{};
			if (FAILED(dxgiAdapter->QueryInterface(IID_PPV_ARGS(adapter3.GetInitAddress()))))
			{
				continue;
			}

			std::unique_ptr<DeviceD3D12> device{ std::make_unique<DeviceD3D12>(factory, std::move(adapter3)) };
			const AdapterInfo& info{ device->GetAdapterInfo() };
			const ResultCode result{ device->Init(effectiveDesc, deviceFactory.Get()) };
			if (result == ResultCode::Success)
			{
				// どの GPU で動いているかを必ず残す(不具合報告・GPU ごとの差の切り分け)。
				ZEN_LOG(LogRhiDevice, Info,
					u8"GPU: {Name}(ベンダー {Vendor} 0x{VendorId:04X} / デバイス 0x{DeviceId:04X} / リビジョン {Revision})"
					u8" ドライバ {Driver} / 専用 VRAM {Vram} MB / 共有メモリ {Shared} MB / レイトレース {Rt}",
					info.name, GetGpuVendorName(info.vendor), info.vendorId, info.deviceId, info.revision, FormatDriverVersion(info),
					info.dedicatedVideoMemoryBytes / (1024ull * 1024ull), info.sharedSystemMemoryBytes / (1024ull * 1024ull),
					device->SupportsRayTracing() ? u8"対応" : u8"非対応");
				return device;
			}
			ZEN_LOG(LogRhiDevice, Info, u8"GPU {Name}(ドライバ {Driver})は使わない: {Reason}", info.name, FormatDriverVersion(info),
				result == ResultCode::UnsupportedHardware
					? u8"機能フロア(SM6.6 / ResourceBindingTier3 / EnhancedBarriers / メッシュシェーダ等)を満たさない"
					: u8"デバイスの初期化に失敗した");
		}

		return nullptr;
	}
}
