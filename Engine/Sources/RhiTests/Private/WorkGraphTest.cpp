// Work Graph(D3D12 / SM 6.8)の最小例: 再帰ノードで K 分木を 1 本たどる。
// 目的は 2 つ: (1) Zen のデバイス(Agility SDK)上で Work Graph が動くか、(2) 記録(record)発行の実コスト。
// Slang にはノードシェーダの組み込みが無く、RHI にも Work Graph の入口が無いので、シェーダは HLSL を dxc で lib_6_8 に、
// ホストは RHI のデバイスから生の ID3D12Device を取り出して直接書く(キュー・資源・バリアは自前。RHI の資源とは混ぜない)。
#include "RhiTestFixture.h"
#include "../Shaders/Generated/WorkGraphShaders.h"
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ios>
#include <iterator>
#include <memory>
#include <vector>

namespace zen::test
{
	namespace
	{
		// WorkGraph.hlsl と一致させる。
		constexpr uint32_t kMaxFanout{ 8 };
		constexpr uint32_t kCounterSpread{ 1024 };
		constexpr uint32_t kCounterCount{ kCounterSpread * 2 };

		struct Params
		{
			uint32_t fanout{ 8 };
			uint32_t leafDepth{ 4 };
			float threshold{ 0.5f };
			uint32_t nodeCount{ 0 };
		};

		struct NodeRecord
		{
			uint32_t node{ 0 };
			uint32_t depth{ 0 };
		};

		[[nodiscard]] uint64_t Pow(const uint64_t base, const uint32_t exponent) noexcept
		{
			uint64_t result{ 1 };
			for (uint32_t i = 0; i < exponent; ++i)
			{
				result *= base;
			}
			return result;
		}

		// 深さ 0..leafDepth の暗黙 K 分木のノード数 = Σ K^d。
		[[nodiscard]] uint64_t NodeCountOf(const uint32_t fanout, const uint32_t leafDepth) noexcept
		{
			uint64_t count{ 0 };
			for (uint32_t d = 0; d <= leafDepth; ++d)
			{
				count += Pow(fanout, d);
			}
			return count;
		}

		// ノードの可視性(w)。根は常に見える。visiblePercent = 100 で全ノードが見える。
		[[nodiscard]] float VisibilityOf(const uint32_t node, const uint32_t visiblePercent) noexcept
		{
			if (node == 0 || visiblePercent >= 100)
			{
				return 1.0f;
			}
			uint32_t h{ node * 0x9E3779B1u };
			h ^= h >> 16;
			h *= 0x85EBCA6Bu;
			h ^= h >> 13;
			return (h % 100u) < visiblePercent ? 1.0f : 0.0f;
		}

		struct Expected
		{
			uint64_t leaves{ 0 };
			uint64_t visited{ 0 }; // 見えたノードの数(根を含む)
		};

		// CPU の参照走査(GPU と同じ規則: 見えないノードの下はたどらない)。
		[[nodiscard]] Expected ReferenceTraversal(const uint32_t fanout, const uint32_t leafDepth, const uint32_t visiblePercent)
		{
			Expected result{};
			std::vector<NodeRecord> stack{ NodeRecord{ 0, 0 } };
			while (!stack.empty())
			{
				const NodeRecord record{ stack.back() };
				stack.pop_back();
				if (VisibilityOf(record.node, visiblePercent) < 0.5f)
				{
					continue;
				}
				++result.visited;
				if (record.depth >= leafDepth)
				{
					++result.leaves;
					continue;
				}
				for (uint32_t j = 0; j < fanout; ++j)
				{
					stack.push_back(NodeRecord{ record.node * fanout + 1 + j, record.depth + 1 });
				}
			}
			return result;
		}

		// 平坦版の期待値: 親の可視性に関わらず、見えるノードを全部数える(葉 = 最深層の index)。
		[[nodiscard]] Expected FlatReference(const uint32_t fanout, const uint32_t leafDepth, const uint32_t visiblePercent)
		{
			Expected result{};
			const uint64_t nodeCount{ NodeCountOf(fanout, leafDepth) };
			const uint64_t firstLeaf{ leafDepth == 0 ? 0 : NodeCountOf(fanout, leafDepth - 1) };
			for (uint64_t i = 0; i < nodeCount; ++i)
			{
				if (VisibilityOf(static_cast<uint32_t>(i), visiblePercent) < 0.5f)
				{
					continue;
				}
				++result.visited;
				if (i >= firstLeaf)
				{
					++result.leaves;
				}
			}
			return result;
		}

		struct RunResult
		{
			bool ok{ false };
			uint64_t leaves{ 0 };
			uint64_t visited{ 0 };
			double minMs{ 0.0 };
			double medianMs{ 0.0 };
			uint64_t backingBytes{ 0 };
		};

		enum class Variant : uint8_t
		{
			Thread,  // thread launch(1 記録 = 1 ノード、1 スレッドが子 K 本を発行)
			Group,   // broadcasting launch(1 記録 = 1 ノード = 1 グループ、スレッド = 子)
			Coalesced, // coalescing launch(1 グループ = 記録 4 本、スレッド = (記録, 子))
			Flat     // 通常の Dispatch で全ノードに触る(床)
		};

		[[nodiscard]] const wchar_t* EntryNameOf(const Variant variant) noexcept
		{
			switch (variant)
			{
			case Variant::Thread:    return L"TraverseThread";
			case Variant::Group:     return L"TraverseGroup";
			default:                 return L"TraverseCoalesced";
			}
		}

		[[nodiscard]] const char* NameOf(const Variant variant) noexcept
		{
			switch (variant)
			{
			case Variant::Thread: return "thread-launch";
			case Variant::Group:  return "broadcasting";
			case Variant::Coalesced: return "coalescing";
			default:              return "flat-dispatch";
			}
		}

		/**
		* 生 D3D12 の足場。RHI からは Agility SDK を読み込んだ ID3D12Device だけを借りる。
		* 自前のキュー・アロケータ・リスト・フェンス・ルートシグネチャ・資源(ノード表・計数・backing memory・タイムスタンプ)。
		*/
		class WorkGraphHarness final
		{
		public:
			explicit WorkGraphHarness(rhi::Device& device)
				: _device{ device.GetD3D12Device() }
			{
			}

			~WorkGraphHarness()
			{
				if (_fenceEvent != nullptr)
				{
					CloseHandle(_fenceEvent);
				}
			}

			[[nodiscard]] static bool IsSupported(rhi::Device& device, D3D12_WORK_GRAPHS_TIER& tier)
			{
				D3D12_FEATURE_DATA_D3D12_OPTIONS21 options{};
				if (FAILED(device.GetD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS21, &options, sizeof(options))))
				{
					tier = D3D12_WORK_GRAPHS_TIER_NOT_SUPPORTED;
					return false;
				}
				tier = options.WorkGraphsTier;
				return tier >= D3D12_WORK_GRAPHS_TIER_1_0;
			}

			// 木を作って GPU へ置く。戻り値 false = 失敗(ADD_FAILURE 済み)。
			[[nodiscard]] bool Init(const uint32_t fanout, const uint32_t leafDepth, const uint32_t visiblePercent)
			{
				_params.fanout = fanout;
				_params.leafDepth = leafDepth;
				_params.threshold = 0.5f;
				const uint64_t nodeCount{ NodeCountOf(fanout, leafDepth) };
				if (fanout > kMaxFanout || nodeCount > 0x7FFFFFFFull)
				{
					ADD_FAILURE() << "木が大きすぎる";
					return false;
				}
				_params.nodeCount = static_cast<uint32_t>(nodeCount);

				if (!CreateQueueAndList() || !CreateRootSignature())
				{
					return false;
				}

				// ノード表(float4 / ノード。w = 可視性)。
				std::vector<float> nodes(nodeCount * 4);
				for (uint64_t i = 0; i < nodeCount; ++i)
				{
					nodes[i * 4 + 0] = 0.0f;
					nodes[i * 4 + 1] = 0.0f;
					nodes[i * 4 + 2] = 0.0f;
					nodes[i * 4 + 3] = VisibilityOf(static_cast<uint32_t>(i), visiblePercent);
				}
				const uint64_t nodeBytes{ nodeCount * 16 };
				_nodeUpload = CreateBuffer(D3D12_HEAP_TYPE_UPLOAD, nodeBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
				// 既定ヒープのバッファは COMMON で作り、暗黙の昇格(COMMON → 読み / コピー先)と ExecuteCommandLists 後の減衰(→ COMMON)に乗る。
				// 明示のバリアはコマンドリスト内で書き状態へ移るところだけ。
				_nodes = CreateBuffer(D3D12_HEAP_TYPE_DEFAULT, nodeBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
				_counters = CreateBuffer(D3D12_HEAP_TYPE_DEFAULT, kCounterCount * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
				_countersZero = CreateBuffer(D3D12_HEAP_TYPE_UPLOAD, kCounterCount * 4, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
				_countersReadback = CreateBuffer(D3D12_HEAP_TYPE_READBACK, kCounterCount * 4, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
				if (!_nodeUpload || !_nodes || !_counters || !_countersZero || !_countersReadback)
				{
					return false;
				}
				{
					void* mapped{ nullptr };
					if (FAILED(_nodeUpload->Map(0, nullptr, &mapped)))
					{
						ADD_FAILURE() << "ノード表の upload を Map できない";
						return false;
					}
					std::memcpy(mapped, nodes.data(), nodeBytes);
					_nodeUpload->Unmap(0, nullptr);
					if (FAILED(_countersZero->Map(0, nullptr, &mapped)))
					{
						ADD_FAILURE() << "計数のゼロ upload を Map できない";
						return false;
					}
					std::memset(mapped, 0, kCounterCount * 4);
					_countersZero->Unmap(0, nullptr);
				}

				// タイムスタンプ(反復ごとに前後 2 つ)。
				D3D12_QUERY_HEAP_DESC queryDesc{};
				queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
				queryDesc.Count = kMaxIterations * 2;
				if (FAILED(_device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(_queryHeap.GetInitAddress()))))
				{
					ADD_FAILURE() << "タイムスタンプのクエリヒープを作れない";
					return false;
				}
				_queryReadback = CreateBuffer(D3D12_HEAP_TYPE_READBACK, kMaxIterations * 2 * sizeof(uint64_t), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
				if (!_queryReadback)
				{
					return false;
				}

				// ノード表を既定ヒープへ。
				if (!BeginList())
				{
					return false;
				}
				_list->CopyResource(_nodes.Get(), _nodeUpload.Get());
				Transition(_nodes.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
				return SubmitAndWait();
			}

			[[nodiscard]] RunResult Run(const Variant variant, const uint32_t iterations)
			{
				RunResult result{};
				if (iterations == 0 || iterations > kMaxIterations)
				{
					ADD_FAILURE() << "反復回数が範囲外";
					return result;
				}

				TRefCountPtr<ID3D12StateObject> stateObject{};
				TRefCountPtr<ID3D12PipelineState> flatPipeline{};
				TRefCountPtr<ID3D12Resource> backing{};
				D3D12_PROGRAM_IDENTIFIER programId{};
				if (variant == Variant::Flat)
				{
					D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
					desc.pRootSignature = _rootSignature.Get();
					desc.CS = D3D12_SHADER_BYTECODE{ shaders::g_CsWorkGraphFlat, sizeof(shaders::g_CsWorkGraphFlat) };
					if (FAILED(_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(flatPipeline.GetInitAddress()))))
					{
						ADD_FAILURE() << "平坦版の PSO を作れない";
						return result;
					}
				}
				else
				{
					if (!CreateWorkGraph(EntryNameOf(variant), stateObject, programId, backing, result.backingBytes))
					{
						return result;
					}
				}

				if (!BeginList())
				{
					return result;
				}
				// 計数をゼロに。
				_list->CopyResource(_counters.Get(), _countersZero.Get());
				Transition(_counters.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

				_list->SetComputeRootSignature(_rootSignature.Get());
				_list->SetComputeRoot32BitConstants(0, sizeof(Params) / 4, &_params, 0);
				_list->SetComputeRootShaderResourceView(1, _nodes->GetGPUVirtualAddress());
				_list->SetComputeRootUnorderedAccessView(2, _counters->GetGPUVirtualAddress());

				if (variant == Variant::Flat)
				{
					_list->SetPipelineState(flatPipeline.Get());
				}
				else
				{
					D3D12_SET_PROGRAM_DESC program{};
					program.Type = D3D12_PROGRAM_TYPE_WORK_GRAPH;
					program.WorkGraph.ProgramIdentifier = programId;
					program.WorkGraph.Flags = D3D12_SET_WORK_GRAPH_FLAG_INITIALIZE;
					if (backing)
					{
						program.WorkGraph.BackingMemory.StartAddress = backing->GetGPUVirtualAddress();
						program.WorkGraph.BackingMemory.SizeInBytes = result.backingBytes;
					}
					_list->SetProgram(&program);
				}

				const NodeRecord root{ 0, 0 };
				for (uint32_t i = 0; i < iterations; ++i)
				{
					_list->EndQuery(_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i * 2);
					if (variant == Variant::Flat)
					{
						_list->Dispatch((_params.nodeCount + 63) / 64, 1, 1);
					}
					else
					{
						D3D12_DISPATCH_GRAPH_DESC dispatch{};
						dispatch.Mode = D3D12_DISPATCH_MODE_NODE_CPU_INPUT;
						dispatch.NodeCPUInput.EntrypointIndex = 0;
						dispatch.NodeCPUInput.NumRecords = 1;
						dispatch.NodeCPUInput.pRecords = &root;
						dispatch.NodeCPUInput.RecordStrideInBytes = sizeof(NodeRecord);
						_list->DispatchGraph(&dispatch);
					}
					UavBarrier();
					_list->EndQuery(_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i * 2 + 1);
				}
				_list->ResolveQueryData(_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, iterations * 2, _queryReadback.Get(), 0);
				Transition(_counters.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
				_list->CopyResource(_countersReadback.Get(), _counters.Get());
				if (!SubmitAndWait())
				{
					return result;
				}

				// 読み戻し。
				{
					void* mapped{ nullptr };
					const D3D12_RANGE range{ 0, kCounterCount * 4 };
					if (FAILED(_countersReadback->Map(0, &range, &mapped)))
					{
						ADD_FAILURE() << "計数の readback を Map できない";
						return result;
					}
					const uint32_t* counters{ static_cast<const uint32_t*>(mapped) };
					for (uint32_t i = 0; i < kCounterSpread; ++i)
					{
						result.leaves += counters[i];
						result.visited += counters[kCounterSpread + i];
					}
					const D3D12_RANGE none{ 0, 0 };
					_countersReadback->Unmap(0, &none);
				}
				{
					void* mapped{ nullptr };
					const D3D12_RANGE range{ 0, iterations * 2 * sizeof(uint64_t) };
					if (FAILED(_queryReadback->Map(0, &range, &mapped)))
					{
						ADD_FAILURE() << "タイムスタンプの readback を Map できない";
						return result;
					}
					uint64_t frequency{ 0 };
					_queue->GetTimestampFrequency(&frequency);
					const uint64_t* stamps{ static_cast<const uint64_t*>(mapped) };
					std::vector<double> ms;
					for (uint32_t i = 0; i < iterations; ++i)
					{
						ms.push_back(static_cast<double>(stamps[i * 2 + 1] - stamps[i * 2]) * 1000.0 / static_cast<double>(frequency));
					}
					const D3D12_RANGE none{ 0, 0 };
					_queryReadback->Unmap(0, &none);
					std::sort(ms.begin(), ms.end());
					result.minMs = ms.front();
					result.medianMs = ms[ms.size() / 2];
				}
				result.ok = true;
				return result;
			}

			[[nodiscard]] const Params& GetParams() const noexcept { return _params; }

		private:
			static constexpr uint32_t kMaxIterations{ 64 };

			[[nodiscard]] TRefCountPtr<ID3D12Resource> CreateBuffer(const D3D12_HEAP_TYPE heapType, const uint64_t bytes, const D3D12_RESOURCE_FLAGS flags, const D3D12_RESOURCE_STATES initialState)
			{
				D3D12_HEAP_PROPERTIES heap{};
				heap.Type = heapType;
				D3D12_RESOURCE_DESC desc{};
				desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
				desc.Width = std::max<uint64_t>(bytes, 256);
				desc.Height = 1;
				desc.DepthOrArraySize = 1;
				desc.MipLevels = 1;
				desc.SampleDesc.Count = 1;
				desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
				desc.Flags = flags;
				TRefCountPtr<ID3D12Resource> resource{};
				if (FAILED(_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr, IID_PPV_ARGS(resource.GetInitAddress()))))
				{
					ADD_FAILURE() << "バッファを作れない: " << bytes << " bytes";
				}
				return resource;
			}

			[[nodiscard]] bool CreateQueueAndList()
			{
				D3D12_COMMAND_QUEUE_DESC queueDesc{};
				queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
				if (FAILED(_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(_queue.GetInitAddress()))))
				{
					ADD_FAILURE() << "キューを作れない";
					return false;
				}
				if (FAILED(_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(_allocator.GetInitAddress()))))
				{
					ADD_FAILURE() << "アロケータを作れない";
					return false;
				}
				if (FAILED(_device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(_list.GetInitAddress()))))
				{
					ADD_FAILURE() << "ID3D12GraphicsCommandList10 を作れない(Agility SDK が古い?)";
					return false;
				}
				if (FAILED(_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress()))))
				{
					ADD_FAILURE() << "フェンスを作れない";
					return false;
				}
				_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
				return _fenceEvent != nullptr;
			}

			// b0 = 定数(Params)、t0 = ノード表(root SRV)、u0 = 計数(root UAV)。
			[[nodiscard]] bool CreateRootSignature()
			{
				D3D12_ROOT_PARAMETER1 parameters[3]{};
				parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
				parameters[0].Constants.ShaderRegister = 0;
				parameters[0].Constants.Num32BitValues = sizeof(Params) / 4;
				parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
				parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
				parameters[1].Descriptor.ShaderRegister = 0;
				parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
				parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
				parameters[2].Descriptor.ShaderRegister = 0;
				parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
				D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
				desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
				desc.Desc_1_1.NumParameters = 3;
				desc.Desc_1_1.pParameters = parameters;

				// d3d12.lib を RhiTests にリンクしないため、Agility SDK のデバイス構成からシリアライズする。
				TRefCountPtr<ID3D12DeviceConfiguration> configuration{};
				if (FAILED(_device->QueryInterface(IID_PPV_ARGS(configuration.GetInitAddress()))))
				{
					ADD_FAILURE() << "ID3D12DeviceConfiguration を取得できない";
					return false;
				}
				TRefCountPtr<ID3DBlob> blob{};
				TRefCountPtr<ID3DBlob> error{};
				if (FAILED(configuration->SerializeVersionedRootSignature(&desc, blob.GetInitAddress(), error.GetInitAddress())))
				{
					ADD_FAILURE() << "ルートシグネチャをシリアライズできない: " << (error ? static_cast<const char*>(error->GetBufferPointer()) : "");
					return false;
				}
				if (FAILED(_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(_rootSignature.GetInitAddress()))))
				{
					ADD_FAILURE() << "ルートシグネチャを作れない";
					return false;
				}
				return true;
			}

			[[nodiscard]] bool CreateWorkGraph(const wchar_t* entry, TRefCountPtr<ID3D12StateObject>& stateObject, D3D12_PROGRAM_IDENTIFIER& programId, TRefCountPtr<ID3D12Resource>& backing, uint64_t& backingBytes)
			{
				TRefCountPtr<ID3D12Device5> device5{};
				if (FAILED(_device->QueryInterface(IID_PPV_ARGS(device5.GetInitAddress()))))
				{
					ADD_FAILURE() << "ID3D12Device5 を取得できない";
					return false;
				}

				D3D12_DXIL_LIBRARY_DESC library{};
				library.DXILLibrary = D3D12_SHADER_BYTECODE{ shaders::g_WorkGraphLib, sizeof(shaders::g_WorkGraphLib) };
				D3D12_GLOBAL_ROOT_SIGNATURE globalRootSignature{ _rootSignature.Get() };
				const D3D12_NODE_ID entrypoint{ entry, 0 };
				D3D12_WORK_GRAPH_DESC workGraph{};
				workGraph.ProgramName = kProgramName;
				workGraph.Flags = D3D12_WORK_GRAPH_FLAG_NONE;
				workGraph.NumEntrypoints = 1;
				workGraph.pEntrypoints = &entrypoint;

				const D3D12_STATE_SUBOBJECT subobjects[]
				{
					{ D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library },
					{ D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &globalRootSignature },
					{ D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &workGraph },
				};
				D3D12_STATE_OBJECT_DESC desc{};
				desc.Type = D3D12_STATE_OBJECT_TYPE_EXECUTABLE;
				desc.NumSubobjects = static_cast<UINT>(std::size(subobjects));
				desc.pSubobjects = subobjects;
				if (FAILED(device5->CreateStateObject(&desc, IID_PPV_ARGS(stateObject.GetInitAddress()))))
				{
					ADD_FAILURE() << "Work Graph の状態オブジェクトを作れない";
					return false;
				}

				TRefCountPtr<ID3D12StateObjectProperties1> properties{};
				TRefCountPtr<ID3D12WorkGraphProperties> workGraphProperties{};
				if (FAILED(stateObject->QueryInterface(IID_PPV_ARGS(properties.GetInitAddress())))
					|| FAILED(stateObject->QueryInterface(IID_PPV_ARGS(workGraphProperties.GetInitAddress()))))
				{
					ADD_FAILURE() << "状態オブジェクトの属性を取得できない";
					return false;
				}
				programId = properties->GetProgramIdentifier(kProgramName);
				const UINT index{ workGraphProperties->GetWorkGraphIndex(kProgramName) };
				D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS requirements{};
				workGraphProperties->GetWorkGraphMemoryRequirements(index, &requirements);
				backingBytes = requirements.MaxSizeInBytes;
				if (backingBytes > 0)
				{
					backing = CreateBuffer(D3D12_HEAP_TYPE_DEFAULT, backingBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
					if (!backing)
					{
						return false;
					}
				}
				return true;
			}

			[[nodiscard]] bool BeginList()
			{
				if (FAILED(_allocator->Reset()) || FAILED(_list->Reset(_allocator.Get(), nullptr)))
				{
					ADD_FAILURE() << "コマンドリストを Reset できない";
					return false;
				}
				return true;
			}

			[[nodiscard]] bool SubmitAndWait()
			{
				if (FAILED(_list->Close()))
				{
					ADD_FAILURE() << "コマンドリストを Close できない";
					return false;
				}
				ID3D12CommandList* lists[]{ _list.Get() };
				_queue->ExecuteCommandLists(1, lists);
				++_fenceValue;
				if (FAILED(_queue->Signal(_fence.Get(), _fenceValue)))
				{
					ADD_FAILURE() << "フェンスを Signal できない";
					return false;
				}
				if (_fence->GetCompletedValue() < _fenceValue)
				{
					_fence->SetEventOnCompletion(_fenceValue, _fenceEvent);
					if (WaitForSingleObject(_fenceEvent, 30000) != WAIT_OBJECT_0)
					{
						ADD_FAILURE() << "GPU の完了を 30 秒待っても来ない(デバイス除去?)" << " hr=0x" << std::hex << _device->GetDeviceRemovedReason();
						return false;
					}
				}
				return SUCCEEDED(_device->GetDeviceRemovedReason());
			}

			void Transition(ID3D12Resource* resource, const D3D12_RESOURCE_STATES before, const D3D12_RESOURCE_STATES after)
			{
				D3D12_RESOURCE_BARRIER barrier{};
				barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				barrier.Transition.pResource = resource;
				barrier.Transition.StateBefore = before;
				barrier.Transition.StateAfter = after;
				barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				_list->ResourceBarrier(1, &barrier);
			}

			void UavBarrier()
			{
				D3D12_RESOURCE_BARRIER barrier{};
				barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
				barrier.UAV.pResource = nullptr;
				_list->ResourceBarrier(1, &barrier);
			}

			static constexpr const wchar_t* kProgramName{ L"ZenWorkGraph" };

			ID3D12Device10* _device{ nullptr };
			Params _params{};
			TRefCountPtr<ID3D12CommandQueue> _queue{};
			TRefCountPtr<ID3D12CommandAllocator> _allocator{};
			TRefCountPtr<ID3D12GraphicsCommandList10> _list{};
			TRefCountPtr<ID3D12Fence> _fence{};
			HANDLE _fenceEvent{ nullptr };
			uint64_t _fenceValue{ 0 };
			TRefCountPtr<ID3D12RootSignature> _rootSignature{};
			TRefCountPtr<ID3D12Resource> _nodeUpload{};
			TRefCountPtr<ID3D12Resource> _nodes{};
			TRefCountPtr<ID3D12Resource> _counters{};
			TRefCountPtr<ID3D12Resource> _countersZero{};
			TRefCountPtr<ID3D12Resource> _countersReadback{};
			TRefCountPtr<ID3D12QueryHeap> _queryHeap{};
			TRefCountPtr<ID3D12Resource> _queryReadback{};
		};

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateWorkGraphDevice(const rhi::ValidationLevel level)
		{
			return rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = level, .rootSignature = TestRootSignatureDesc() });
		}

		void DrainValidation(rhi::Device& device)
		{
			device.WaitIdle();
			for (const String& message : device.DrainValidationMessages())
			{
				ADD_FAILURE() << AsChar(message.c_str());
			}
		}
	}

	// (1) 動くか: 再帰ノードが K 分木をたどり、葉と訪問の数が CPU の参照走査と一致する(全可視と部分可視、2 つの起動形)。
	TEST(WorkGraphTest, RecursiveNodeTraversesTree)
	{
		const std::unique_ptr<rhi::Device> device{ CreateWorkGraphDevice(rhi::ValidationLevel::DebugLayer) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません";
		}
		device->ClearValidationMessages();
		D3D12_WORK_GRAPHS_TIER tier{};
		if (!WorkGraphHarness::IsSupported(*device, tier))
		{
			GTEST_SKIP() << "Work Graphs 非対応(tier=" << static_cast<int32_t>(tier) << ")";
		}

		constexpr uint32_t kFanout{ 8 };
		constexpr uint32_t kLeafDepth{ 4 }; // 4681 ノード・4096 葉
		for (const uint32_t visiblePercent : { 100u, 60u })
		{
			WorkGraphHarness harness{ *device };
			ASSERT_TRUE(harness.Init(kFanout, kLeafDepth, visiblePercent));
			const Expected expected{ ReferenceTraversal(kFanout, kLeafDepth, visiblePercent) };
			for (const Variant variant : { Variant::Thread, Variant::Group, Variant::Coalesced, Variant::Flat })
			{
				const RunResult result{ harness.Run(variant, 2) };
				ASSERT_TRUE(result.ok) << NameOf(variant) << " visible=" << visiblePercent;
				// 2 回走らせるので計数は 2 倍。
				if (variant == Variant::Flat)
				{
					// 平坦版は親の可視性に関わらず全ノードを見る(部分可視では木の走査より多い)。
					const Expected flat{ FlatReference(kFanout, kLeafDepth, visiblePercent) };
					EXPECT_EQ(result.leaves, flat.leaves * 2) << NameOf(variant) << " visible=" << visiblePercent;
					EXPECT_EQ(result.visited, flat.visited * 2) << NameOf(variant) << " visible=" << visiblePercent;
				}
				else if (variant == Variant::Group || variant == Variant::Coalesced)
				{
					EXPECT_EQ(result.leaves, expected.leaves * 2) << NameOf(variant) << " visible=" << visiblePercent;
					// broadcasting / coalescing は根を判定しない(根の分だけ少ない)。
					EXPECT_EQ(result.visited, (expected.visited - 1) * 2) << NameOf(variant) << " visible=" << visiblePercent;
				}
				else
				{
					EXPECT_EQ(result.leaves, expected.leaves * 2) << NameOf(variant) << " visible=" << visiblePercent;
					EXPECT_EQ(result.visited, expected.visited * 2) << NameOf(variant) << " visible=" << visiblePercent;
				}
				std::printf("[WorkGraph] %-13s visible=%3u%% nodes=%u leaves=%llu backing=%llu bytes gpu=%.3f ms\n",
					NameOf(variant), visiblePercent, harness.GetParams().nodeCount,
					result.leaves / 2, result.backingBytes, result.minMs);
			}
		}
		DrainValidation(*device);
	}

	// (2) 記録発行の実コスト(計測。検証なしデバイス)。全可視の木で、記録 1 本あたりの GPU 時間を起動形ごとに出す。
	// 平坦版 = 同じノード表に通常の Dispatch で触る床。
	// 実行: Zen-RhiTests.exe --gtest_also_run_disabled_tests --gtest_filter=WorkGraphTest.DISABLED_RecordIssueCost
	TEST(WorkGraphTest, DISABLED_RecordIssueCost)
	{
		const std::unique_ptr<rhi::Device> device{ CreateWorkGraphDevice(rhi::ValidationLevel::Disabled) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません";
		}
		D3D12_WORK_GRAPHS_TIER tier{};
		if (!WorkGraphHarness::IsSupported(*device, tier))
		{
			GTEST_SKIP() << "Work Graphs 非対応(tier=" << static_cast<int32_t>(tier) << ")";
		}

		struct Shape
		{
			uint32_t fanout;
			uint32_t leafDepth;
			uint32_t visiblePercent;
		};
		constexpr Shape kShapes[]
		{
			{ 8, 0, 100 },  // 1 ノード = 固定費
			{ 8, 5, 100 },  // 37,449
			{ 8, 6, 100 },  // 299,593
			{ 8, 7, 100 },  // 2,396,745
			{ 2, 20, 100 }, // 2,097,151(深い木)
			{ 8, 7, 60 },   // 部分可視
		};
		constexpr uint32_t kIterations{ 16 };
		std::printf("[WorkGraph] %-13s %6s %5s %4s %10s %10s %9s %9s %10s %12s\n",
			"variant", "fanout", "depth", "vis", "nodes", "visited", "min ms", "med ms", "ns/record", "backing MB");
		for (const Shape& shape : kShapes)
		{
			WorkGraphHarness harness{ *device };
			ASSERT_TRUE(harness.Init(shape.fanout, shape.leafDepth, shape.visiblePercent));
			const Expected expected{ ReferenceTraversal(shape.fanout, shape.leafDepth, shape.visiblePercent) };
			for (const Variant variant : { Variant::Thread, Variant::Group, Variant::Coalesced, Variant::Flat })
			{
				const RunResult result{ harness.Run(variant, kIterations) };
				ASSERT_TRUE(result.ok) << NameOf(variant);
				const Expected expectedOf{ variant == Variant::Flat ? FlatReference(shape.fanout, shape.leafDepth, shape.visiblePercent) : expected };
				// 根を判定しない起動形は、根が葉の木(depth 0)では葉を数えない。
				const uint64_t expectedLeaves{ (variant != Variant::Thread && variant != Variant::Flat && shape.leafDepth == 0) ? 0 : expectedOf.leaves };
				EXPECT_EQ(result.leaves, expectedLeaves * kIterations) << NameOf(variant);
				const uint64_t visited{ result.visited / kIterations };
				// 記録数 = たどったノード数(平坦版は全ノード)。
				const uint64_t records{ variant == Variant::Flat ? harness.GetParams().nodeCount : expected.visited };
				std::printf("[WorkGraph] %-13s %6u %5u %3u%% %10u %10llu %9.4f %9.4f %10.2f %12.2f\n",
					NameOf(variant), shape.fanout, shape.leafDepth, shape.visiblePercent, harness.GetParams().nodeCount,
					visited, result.minMs, result.medianMs,
					result.minMs * 1.0e6 / static_cast<double>(std::max<uint64_t>(records, 1)),
					static_cast<double>(result.backingBytes) / (1024.0 * 1024.0));
				std::fflush(stdout);
			}
		}
	}
}
