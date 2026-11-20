#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnRenderCore/ShaderConstantSlot.h>
#include "GBuffer/GBufferPass.h"
#include "Common/SpdPass.h"
#include "VisBuffer/MeshletCullPass.h"
#include "VisBuffer/MeshletScene.h"
#include "VisBuffer/VisBufferPass.h"
#include "VisBuffer/VisBufferSwRasterPass.h"
#include "SwRasterTestCounters.h"
#include "VisBuffer/VisBufferResolvePass.h"
#include "Common/HzbPass.h"
#include "Shadow/CascadedShadowRenderer.h"
#include "Shadow/MeshletShadowPass.h"
#include "Debug/DebugViewPass.h"
#include "Post/VelocityPass.h"
#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RendererDrawListTags.h> // DrawListTags::ShadowReceiver / ShadowReceiverPacketKind
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h> // ページ化メッシュの書き出し / 読み込み(PagedHierarchyCullMatchesFlatCullAndRequests)
#include <ZenTesting/TempDirectory.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <Passes/ShadowCascadeFit.CsShadowCascadeFit.g.h>
#include <cmath>
#include <cstdio>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <system_error>
#include <vector>

// メッシュレット GPU カリング → VisBuffer ラスタを実 GPU で一気通貫実行し、可視リスト/描画引数を
// リードバックで検証する(ラスタは full validation 下で indirect + count buffer 実行の健全性を確認)。
namespace zen::test
{
	namespace
	{
		// カメラ(0,0,-2)から見える XY 平面クアッド(z=0.5)。三角形の幾何法線は -Z(コーンがカメラを向く)。
		RenderMeshData MakeQuadMesh()
		{
			RenderMeshData mesh{};
			const float positions[4][2]{ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { -0.5f, 0.5f }, { 0.5f, 0.5f } };
			for (const auto& p : positions)
			{
				StaticMeshVertex v{};
				v.position[0] = p[0];
				v.position[1] = p[1];
				v.position[2] = 0.5f;
				v.normal[2] = -1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 2, 1, 1, 2, 3 }; // 幾何法線 -Z のワインディング
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.5f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
			return mesh;
		}

		// 起伏付きグリッド(cells×cells)。XY 平面・法線 -Z(カメラ向き)。起伏で簡約に実誤差が出るので
		// クラスタ LOD DAG が複数段に育つ(= cut のレベル選択を検証できる)。中心を原点近くに置く。
		RenderMeshData MakeBumpyGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			const float half{ static_cast<float>(cells) * 0.5f };
			for (uint32_t y = 0; y <= cells; ++y)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = (static_cast<float>(x) - half) * 0.1f;
					v.position[1] = (static_cast<float>(y) - half) * 0.1f;
					v.position[2] = 0.5f + 0.15f * std::sin(static_cast<float>(x) * 0.6f) * std::cos(static_cast<float>(y) * 0.6f);
					v.normal[2] = -1.0f;
					mesh.vertices.push_back(v);
				}
			}
			const auto at{ [&](uint32_t x, uint32_t y) { return y * (cells + 1) + x; } };
			for (uint32_t y = 0; y < cells; ++y)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ at(x, y) }, i10{ at(x + 1, y) }, i01{ at(x, y + 1) }, i11{ at(x + 1, y + 1) };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -half * 0.1f, -half * 0.1f, 0.3f };
			mesh.boundsMax = Vector3f{ half * 0.1f, half * 0.1f, 0.7f };
			return mesh;
		}

		class MeshletVisBufferTest : public ::testing::Test
		{
		protected:
			// 既定はデバッグレイヤだけ(GBV は 1 件あたり数秒増える)。GBV 付きの代表は MeshletVisBufferGbvTest。
			[[nodiscard]] virtual rhi::ValidationLevel GetValidationLevel() const { return rhi::ValidationLevel::DebugLayer; }
			// 静止カメラの遮蔽がオクルージョン OFF の深度とバイト一致に収束するか(probeBits = HZB の矩形の bit。主ビューの既定は両方 On)。
			// vertexRefine = 頂点の矩形の判定(r.VisBuffer.Occlusion.VertexRefine)。survivors = 単相の最終フレームの生存クラスタ数、
			// phase2Revived = 二相の最終フレームの相 2 の復活クラスタ数(任意)。
			// ortho = 正射影のメインビュー(オクルーダは透視と同じ奥の範囲を隠す大きさにし、その縁のすぐ内側に隠れた小クアッドを足す)。
			// clusterBox = クラスタの箱の判定(r.VisBuffer.Occlusion.ClusterBox)、stripBoxes = 箱を持たないメッシュ(古い cook と同じ)で描く。
			void RunStaticCameraOcclusionConvergence(uint32_t probeBits, bool vertexRefine = false, uint32_t* survivors = nullptr,
				uint32_t* phase2Revived = nullptr, bool ortho = false, bool clusterBox = false, bool stripBoxes = false);
			// カメラが動き、前フレームの画面の外だった部分が見える場面で、ClampToScreen の相1 が落とした物を相2 が拾い直すか(ortho = 正射影)。
			// probeTexels = 読むテクセルの 1 辺の上限(r.VisBuffer.Occlusion.ProbeTexels。bit 24..29)。
			void RunTwoPhaseRescueOnPan(bool ortho, bool vertexRefine = false, uint32_t probeTexels = 0, bool clusterBox = false);
			// SW ラスタの wave 詰め(r.VisBuffer.SwRaster.WavePack)と旧版(1 グループ 1 クラスタ)の hybrid の VisBuffer・深度の
			// 比較の結果。poison = 先に全受理・分類なしのカリングで密リストを空きでない値で埋めたビュー。
			struct SwWavePackComparison final
			{
				uint32_t live{ 0 };
				uint32_t hwCount{ 0 };
				uint32_t staleAfterSw{ 0 };   // 新版のカリングの密リストで、SW 区画の後ろ(新版の起動範囲の中)に残っている空きでない値の数
				uint32_t swPixels{ 0 };       // 旧版の絵で SW 担当のクラスタ(slot >= hwCount)が描いた画素
				uint32_t swPixelsLeft{ 0 };   // そのうち画面の左半分 / 右半分
				uint32_t swPixelsRight{ 0 };
				uint32_t maxTriangleIndex{ 0 };
				uint32_t swInstances{ 0 };    // SW の画素を描いたインスタンスの数
				uint32_t payloadMismatch{ 0 };
				uint32_t depthMismatch{ 0 };
			};
			// 比べる新しい版(旧版 = 1 グループ 1 クラスタの矩形版)。WavePack = r.VisBuffer.SwRaster.WavePack、Scanline = r.VisBuffer.SwRaster.Scanline。
			enum class SwVariant : uint32_t { WavePack, Scanline };
			[[nodiscard]] SwWavePackComparison RunSwWavePackComparison(const MeshletScene& scene, const Matrix44f& viewProj,
				const MeshletCullViewParams& poisonView, const MeshletCullViewParams& view, uint32_t size, bool forceClipPath,
				SwVariant variant = SwVariant::WavePack);
			// 同じカリング結果から [全面 HW先行, cull印 HW先行, 全面 SW先行, cull印 SW先行, 頂点印 HW先行, 頂点印 SW先行] を描く。
			enum class SwTileKernel : uint32_t { Box, Scanline, WavePack };
			struct SwTileComparison final
			{
				std::array<std::vector<uint32_t>, 6> payload{};
				std::array<std::vector<uint32_t>, 6> depthBits{};
				uint32_t live{ 0 };
				uint32_t hwCount{ 0 };
				uint32_t markedTiles{ 0 };
				uint32_t clearGroups{ 0 };
				uint32_t mergeInstances{ 0 };
			};
			[[nodiscard]] SwTileComparison RunSwTileComparison(const MeshletScene& scene, const Matrix44f& viewProj,
				const MeshletCullViewParams& view, uint32_t width, uint32_t height, SwTileKernel kernel = SwTileKernel::Box,
				const MeshletInstanceGpu* gpuRangeInstance = nullptr);

			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = GetValidationLevel(), .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_materialShaders.reset(); // device 破棄より前に PSO を返す
				_psoCache.reset();  // 同上(共有パス PSO)
				_resource.Destroy(*_device);
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/**
			* slot0 の結線(既定マテリアル)。本番と同じ供給源(MaterialShaderCache の既定 PSO)から
			* GBuffer 直描き/VisBuffer リゾルブの両 PSO を引く。
			*/
			[[nodiscard]] MeshMaterialBinding MakeDefaultBinding()
			{
				if (_materialShaders == nullptr)
				{
					_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
				}
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = 0;
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			// 受光面の再投影のテスト共通の入力。fitBuffer が有効なら GPU フィット SDSM の経路(散布・カリングともカスケード行列を
			// フィットバッファの fitCascade 区画から読む。CPU の prevViewProj には単位行列を入れ、読んでいないことを確かめる)。
			struct ReceiverReprojRun final
			{
				Matrix44f mainViewProj{};
				Vector3f mainCameraPos{ 0.0f, 0.0f, -2.0f };
				const MeshletScene* receiverScene{ nullptr };
				const MeshletScene* casterScene{ nullptr };
				Matrix44f lightViewProj{};
				float lodScale{ 0.0f };
				rhi::BufferHandle fitBuffer{};
				uint32_t fitCascade{ 0 };
				bool currentFrame{ true };
				bool reproject{ true };
				bool multiView{ false }; // 本番の CSM と同じ一括カリング(AddMultiViewPasses)で回す
				// 深度に無い受光面の印(MeshletShadowContext::forwardReceivers / receiverBounds。ShadowReceiverReprojectionGpuFit.md §7)。
				Span<const DrawPacket> forwardReceivers{};
				Span<const BoxSphereBounds> receiverBounds{};
				// 本番の r.Shadow.Meshlet.Async と同じく、受光面 HZB とカリングを async compute のスコープで積む
				// (印のラスタはグラフィックス、散布以降は compute = キュー間の待ちを通す)。
				bool asyncCompute{ false };
				// 受光面を広げる距離(影テクセル。本番の既定 = r.Shadow.Meshlet.Occlusion.ReceiverReachTexels 5)。
				uint32_t receiverReachTexels{ 5 };
			};

			/**
			* メインビューで受光面だけを描いた深度を作り、受光面 HZB を積み(CascadedShadowRenderer::AddReceiverHzbPasses)、
			* キャスターを影のカリングに通して counters の先頭 16B({可視インスタンス, 予約スロット, 生存クラスタ, -})を返す。
			*/
			// survivors が非 null なら、生き残ったクラスタのインスタンス番号(昇順)も返す(個数が同じでも入れ替わりを見逃さない)。
			[[nodiscard]] std::array<uint32_t, 4> RunReceiverReproj(const ReceiverReprojRun& run, const uint32_t mainRes, const uint32_t shadowRes,
				std::vector<uint32_t>* survivors = nullptr)
			{
				MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
				VisBufferPass mainRaster{ *_device, *_shaders, *_psoCache };
				CascadedShadowRenderer shadowRenderer{ *_device, *_shaders, *_psoCache };
				shadowRenderer.Settings().resolution = shadowRes;
				RenderGraph graph{ *_device, *_pool };

				MeshletCullViewParams mainCullView{};
				BuildMeshletFrustumPlanes(run.mainViewProj, mainCullView.frustumPlanes);
				mainCullView.cameraPos = run.mainCameraPos;
				mainCullView.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
				mainCullView.lodScale = 0.5f * static_cast<float>(mainRes);
				mainCullView.lodPixelThreshold = 0.0f;
				const MeshletCullOutputs mainCull{ cull.AddPasses(graph, *run.receiverScene, mainCullView) };
				const VisBufferOutput mainVis{ mainRaster.AddPass(graph, mainRes, mainRes, *run.receiverScene, mainCull, run.mainViewProj) };

				const bool fitMode{ run.fitBuffer.IsValid() };
				const RGBufferHandle fit{ fitMode
					? graph.ImportBuffer(u8"ReceiverReprojFit", run.fitBuffer, _device->GetBufferDesc(run.fitBuffer),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute)
					: RGBufferHandle{} };
				MeshletShadowContext context{};
				context.occlusionReproject = true;
				context.sceneDepth = mainVis.depth;
				context.sceneWidth = mainRes;
				context.sceneHeight = mainRes;
				context.invMainViewProj = run.mainViewProj.InverseFast();
				context.forwardReceivers = run.forwardReceivers;
				context.receiverBounds = run.receiverBounds;
				context.receiverReachTexels = run.receiverReachTexels;
				std::optional<RenderGraph::AsyncComputeScope> asyncScope{};
				if (run.asyncCompute)
				{
					asyncScope.emplace(graph, true);
				}
				const uint32_t hzbIndex{ fitMode ? run.fitCascade : 0u };
				const CascadedShadowRenderer::ReceiverHzbSet receivers{ shadowRenderer.AddReceiverHzbPasses(graph, context,
					hzbIndex + 1, fitMode ? nullptr : &run.lightViewProj, fit) };
				EXPECT_TRUE(receivers.valid && receivers.hzb[hzbIndex].IsValid()) << "受光面 HZB が積まれていない";

				MeshletCullViewParams view{};
				BuildMeshletShadowFrustumPlanes(run.lightViewProj, view.frustumPlanes);
				view.orthoLod = true;
				view.coneCullEnabled = false;
				view.lodScale = run.lodScale;
				view.lodPixelThreshold = 0.0f;
				if (fitMode)
				{
					view.cascadeFit = fit;
					view.cascadeFitOffsetBytes = run.fitCascade * 256u;
				}
				if (run.reproject)
				{
					view.hzb = receivers.hzb[hzbIndex];
					view.hzbWidth = receivers.hzbDim;
					view.hzbHeight = receivers.hzbDim;
					view.hzbMipCount = receivers.hzbLevels;
					view.occlusionEnabled = true;
					view.occlusionOrtho = true;
					view.occlusionMinHzbTexels = 4; // 小解像度では粗い mip の保守化を外す
					view.prevViewProj = fitMode ? Matrix44f::Identity : run.lightViewProj;
					view.occlusionCurrentFrame = run.currentFrame;
				}
				MeshletCullOutputs out{};
				if (run.multiView)
				{
					MeshletCullOutputs outs[1]{};
					cull.AddMultiViewPasses(graph, *run.casterScene, Span<const MeshletCullViewParams>{ &view, 1 }, outs);
					out = outs[0];
				}
				else
				{
					out = cull.AddPasses(graph, *run.casterScene, view);
				}
				asyncScope.reset(); // 読み戻しはグラフィックス(compute → graphics の待ちも通す)

				// readback: [counters 16B | 密な可視リスト capacity × 8B({instanceIndex, meshletIndex})]。
				const uint64_t listBytes{ static_cast<uint64_t>(out.capacity) * 8 };
				const uint64_t totalBytes{ 16 + listBytes };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ReceiverReprojReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ReceiverReprojReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData
				{
					RGBufferReadAccess counters{};
					RGBufferReadAccess list{};
				};
				graph.AddComputePass<CopyData>(u8"ReceiverReprojCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.counters = builder.Read(out.counters, rhi::PipelineAccess::CopySrc);
						data.list = builder.Read(out.visibleList, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, listBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
						ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.list), 0, listBytes);
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				std::array<uint32_t, 4> counters{};
				std::memcpy(counters.data(), bytes, 16);
				if (survivors != nullptr)
				{
					survivors->clear();
					const uint32_t live{ (std::min)(counters[2], out.capacity) };
					const auto* entries{ reinterpret_cast<const uint32_t*>(bytes + 16) };
					for (uint32_t i = 0; i < live; ++i)
					{
						survivors->push_back(entries[i * 2]);
					}
					std::sort(survivors->begin(), survivors->end());
				}
				_device->DestroyBuffer(readback);
				return counters;
			}

			/**
			* 互いに別のリゾルブ PSO(= 別バケット)を持つ既定マテリアルの結線を count 個作る
			* (バケット index を押し上げてバケット数の上限を突く用。PSO はキャッシュが所有)。
			*/
			[[nodiscard]] std::vector<MeshMaterialBinding> MakeDistinctBucketBindings(const uint32_t count)
			{
				std::vector<MeshMaterialBinding> bindings{};
				const Span<const std::byte> resolvePs{
					_shaders->GetBytecode("Passes.VisBufferResolve", "CsVisBufferResolveDefault") };
				for (uint32_t i = 0; i < count; ++i)
				{
					MeshMaterialBinding binding{ MakeDefaultBinding() };
					const std::string key{ "bucket-padding-" + std::to_string(i) };
					binding.resolvePipeline = _materialShaders->GetOrCreate(key, resolvePs, MaterialVertexPath::VisBufferResolve);
					bindings.push_back(binding);
				}
				return bindings;
			}

			/**
			* 1 メッシュレットのクアッド(_resource)を binding で描いた 64×64 VisBuffer の payload を返す。
			* paddingBuckets > 0 なら先に別バケットのクアッドを画面外(x=+50)へ置き、binding のバケット index を
			* paddingBuckets 以上へ押し出す。cameraPos はカリング(backface cone)の視点。
			*/
			[[nodiscard]] std::vector<uint32_t> RenderQuadPayloads(const MeshMaterialBinding& binding,
				const Matrix44f& viewProj, const Vector3f& cameraPos, const uint32_t paddingBuckets,
				const uint32_t materialParamsSrv = 0xFFFFFFFFu)
			{
				constexpr uint32_t kSize{ 64 };
				MeshFeature meshes{ *_device };
				std::vector<MeshHandle> handles{};
				const Matrix44f offscreen{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 50.0f, 0.0f, 0.0f }) };
				for (const MeshMaterialBinding& padding : MakeDistinctBucketBindings(paddingBuckets))
				{
					handles.push_back(meshes.AcquireMesh(_resource, { padding }, offscreen));
				}
				handles.push_back(meshes.AcquireMesh(_resource, { binding }, Matrix44f::Identity));
				MeshletScene scene{ *_device };
				scene.Update(meshes);
				EXPECT_EQ(scene.InstanceCount(), paddingBuckets + 1);
				EXPECT_GE(scene.ResolveBuckets().size(), size_t{ paddingBuckets } + 1) << "binding のバケットは padding の後ろ";

				MeshletCullViewParams view{};
				for (float(&plane)[4] : view.frustumPlanes)
				{
					plane[3] = 1.0f;
				}
				view.cameraPos = cameraPos;

				MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
				VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
				RenderGraph graph{ *_device, *_pool };
				const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
				const VisBufferOutput vis{ visBuffer.AddPass(graph, kSize, kSize, scene, outputs, viewProj,
					false, MaterialBufferRef{ .srvIndex = materialParamsSrv }) };

				// VisBuffer(R32_UINT・row pitch 256B)を readback(Write 宣言でコピーパスを root 化)。
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kSize * 256,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"QuadPayloadReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"QuadPayloadReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kSize * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyPassData
				{
					RGTextureSRV vis{};
				};
				graph.AddComputePass<CopyPassData>(u8"QuadPayloadCopy",
					[&](ComputePassBuilder& builder, CopyPassData& data)
					{
						data.vis = builder.Read(graph.CreateSRV(vis.visBuffer), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, texture = vis.visBuffer](
						const RenderGraphRegistry& registry, const CopyPassData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(texture), 0, 0);
					});
				graph.Compile();
				const rhi::SyncPoint syncPoint{ graph.Execute() };
				_device->WaitCpu(syncPoint);

				std::vector<uint32_t> payloads(size_t{ kSize } * kSize);
				const uint8_t* rows{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kSize; ++y)
				{
					std::memcpy(payloads.data() + size_t{ y } * kSize, rows + size_t{ y } * 256, kSize * sizeof(uint32_t));
				}
				for (const MeshHandle& handle : handles)
				{
					meshes.ReleaseMesh(handle);
				}
				_device->DestroyBuffer(readback);
				return payloads;
			}

			/**
			* Masked(アルファテスト)の VisBuffer 統合: masked スロットは opaque uber PSO では描かれず、
			* バケット毎の masked dispatch(エンジン MS `MsVisBufferRasterMasked` + マスク評価 PS)が
			* uv.x >= 0.5 の画素を discard して描く(テスト材 = PsVisBufferRasterMaskedTest。cook 非依存)。
			* クアッド UV は x = pos.x + 0.5([0,1])。X ミラー viewProj で uv.x=0 側が画面右に写る:
			* 右半分(uv.x < 0.5)= payload あり / 左半分(uv.x >= 0.5)= discard = payload 0。
			* 「左半分が 0」は同時に「opaque uber が masked スロットを描いていない」ことの検証でもある
			* (opaque が描くとマスク無視の payload が入る)。paddingBuckets = masked バケットの index を押し出す数。
			*/
			void ExpectMaskedRasterDiscards(const uint32_t paddingBuckets)
			{
				RenderMeshData meshData{ MakeQuadMesh() };
				for (StaticMeshVertex& v : meshData.vertices)
				{
					v.uv[0] = v.position[0] + 0.5f;
					v.uv[1] = v.position[1] + 0.5f;
				}
				BuildMeshlets(meshData);
				ASSERT_EQ(meshData.meshlets.size(), 1u);
				_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferMaskedQuad");
				_uploads->Flush();

				// X ミラー(実カメラと同じスクリーン巻き方向 = back cull 契約)。
				const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };

				MeshMaterialBinding binding{ MakeDefaultBinding() };
				binding.masked = true;
				binding.visBufferMaskPipeline = _materialShaders->GetOrCreate(
					"visbuffer-masked-test",
					_shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest"),
					MaterialVertexPath::VisBufferMask);
				ASSERT_TRUE(binding.visBufferMaskPipeline.IsValid());

				// マスク PS の params 引き先(テスト材は読まないが Load は走る。ゼロ 16B で十分)。
				const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = 16,
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"MaskedTestParams" }) };
				std::memset(_device->GetMappedAddress(materialParams), 0, 16);

				const std::vector<uint32_t> payloads{ RenderQuadPayloads(binding, viewProj,
					Vector3f{ 0.0f, 0.0f, -2.0f }, paddingBuckets, _device->GetSrvIndex(materialParams)) };
				_device->DestroyBuffer(materialParams);
				// px40 → ndc 0.25 → pos.x=-0.25 → uv.x=0.25 < 0.5 = 描かれる。
				EXPECT_NE(payloads[32 * 64 + 40], 0u) << "uv.x < 0.5 側はマスクラスタが描く";
				// px24 → ndc -0.25 → pos.x=0.25 → uv.x=0.75 >= 0.5 = discard(opaque uber も描いていない)。
				EXPECT_EQ(payloads[32 * 64 + 24], 0u) << "uv.x >= 0.5 側は discard される";
				EXPECT_EQ(payloads[2 * 64 + 2], 0u) << "背景はクリア値のまま";
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			StaticMeshRenderResource _resource{};
		};

		// GPU-based validation(GBV)付きで回す代表。GBV でしか拾えないもの(一様でない DescriptorHandle の nonuniform
		// 付け忘れ = ERROR 1451 など)を、カリング(インスタンスごとのハンドル・HZB 遮蔽・二相の再判定・風の境界)・SW/HW ラスタ・
		// マスクのラスタ・リゾルブ(画素ごとのマテリアル)・両 G-Buffer writer・デバッグ表示の経路で見る。本番構成の全体は RenderCheck の gpu-validation シナリオが GBV 付きで描く。
		class MeshletVisBufferGbvTest : public MeshletVisBufferTest
		{
		protected:
			[[nodiscard]] rhi::ValidationLevel GetValidationLevel() const override { return rhi::ValidationLevel::Full; }
		};
	}

	TEST_F(MeshletVisBufferTest, CullListsVisibleMeshletAndRasterExecutes)
	{
		// cook(meshlet + LOD)→ GPU リソース → シーン。
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferTestQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		// 非恒等行列のカナリア: モデルは +0.8(X)・viewProj は X ミラー+0.8 で相殺=クアッドは中心に戻る。
		// どちらかの行列規約(カラムメジャー/転置)が壊れると平行移動が消えて中心画素の golden が落ちる。
		// viewProj の X ミラー(scale -1)は実カメラ(RH ビュー行列は X 反転を含む)と同じスクリーン巻き
		// 方向にするため(ラスタは back cull=レガシー G-Buffer と同一契約)。
		const Matrix44f model{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.8f, 0.0f, 0.0f }) };
		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.8f, 0.0f, 0.0f }) };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, model) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);
		ASSERT_EQ(scene.VisibleMeshletCapacity(), 1u);

		// 全受理フラスタム(法線 0・w 正)+ LOD0 固定(threshold 0)。カメラはクアッドの正面(-Z 側)。
		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f;
		}
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		// リードバック先(counters 16B + visibleList 8B(+pad) + drawArgs 16B + visibleInstances 16B)。
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 80,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"MeshletCullReadback" }) };

		// リゾルブが読む既定マテリアル(paramOffset 0 = 赤)。Upload 常駐の生バッファで供給する。
		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"ResolveMaterialParams" }) };
		GpuMaterial redMaterial{};
		redMaterial.baseColor[0] = 1.0f;
		redMaterial.baseColor[1] = 0.0f;
		redMaterial.baseColor[2] = 0.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), &redMaterial, sizeof(redMaterial));

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		ASSERT_EQ(outputs.capacity, 1u);
		const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		ASSERT_TRUE(vis.visBuffer.IsValid());
		const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis,
			viewProj, view.cameraPos, MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };

		// G-Buffer baseColor の画素 golden(中心=マテリアル色 / 角=クリア値)。
		const rhi::BufferHandle pixelReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"ResolvePixelReadback" }) };
		const RGBufferHandle pixelReadbackHandle{ graph.ImportBuffer(u8"ResolvePixelReadback", pixelReadback,
			rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct PixelCopyPassData
		{
			RGTextureSRV baseColor{};
		};
		graph.AddComputePass<PixelCopyPassData>(u8"ResolvePixelCopy",
			[&](ComputePassBuilder& builder, PixelCopyPassData& data)
			{
				data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(pixelReadbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[pixelReadback, texture = gbuffer.baseColor](
				const RenderGraphRegistry& registry, const PixelCopyPassData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(pixelReadback, 0, registry.GetTexture(texture), 0, 0);
			});

		struct ReadbackPassData
		{
			RGBufferReadAccess counters{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess drawArgs{};
			RGBufferReadAccess visibleInstances{};
			RGTextureSRV visBuffer{};
		};
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CullReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = 80, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		graph.AddComputePass<ReadbackPassData>(u8"CullReadbackCopy",
			[&](ComputePassBuilder& builder, ReadbackPassData& data)
			{
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				data.visibleList = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
				data.drawArgs = builder.Read(outputs.meshDispatchArgs, rhi::PipelineAccess::CopySrc);
				data.visibleInstances = builder.Read(outputs.visibleInstances, rhi::PipelineAccess::CopySrc);
				// VisBuffer を消費して(未消費パスの自動カリング回避)ラスタを実行させる。
				// 画素 golden は後段のマテリアルリゾルブと一緒に足す(ここでは実行+validation クリーンを確認)。
				data.visBuffer = builder.Read(graph.CreateSRV(vis.visBuffer), rhi::PipelineAccess::SrvCompute);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const ReadbackPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.visibleList), 0, 8);
				ctx.CopyBuffer(readback, 32, registry.GetBuffer(data.drawArgs), 0, 16);
				ctx.CopyBuffer(readback, 48, registry.GetBuffer(data.visibleInstances), 0, 16);
			});

		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		uint32_t results[20]{};
		std::memcpy(results, _device->GetMappedAddress(readback), sizeof(results));
		EXPECT_EQ(results[12], 0u) << "visibleInstances.lodOffset";
		EXPECT_EQ(results[13], 1u) << "visibleInstances.lodCount";
		EXPECT_EQ(results[14], 0u) << "visibleInstances.baseOffset";
		EXPECT_EQ(results[0], 1u) << "可視インスタンス数";
		EXPECT_EQ(results[1], 1u) << "合計スロット数";
		EXPECT_EQ(results[4], 0u) << "visibleList.instanceIndex";
		EXPECT_EQ(results[5], 0u) << "visibleList.meshletIndex(0xFFFFFFFF = 空きスロット)";
		// 描画は単一コマンドの DispatchMesh: グループ数 = 合計スロット数(1 グループ = 1 メッシュレット)。
		EXPECT_EQ(results[8], 1u) << "DispatchMesh のグループ数 X(= 合計スロット数)";
		EXPECT_EQ(results[9], 1u) << "グループ数 Y";
		EXPECT_EQ(results[10], 1u) << "グループ数 Z";

		// baseColor: B8G8R8A8。中心(32,32) = クアッド内 → 赤 / 角(2,2) = 無効画素 discard → クリア(0)。
		const uint8_t* pixels{ static_cast<const uint8_t*>(_device->GetMappedAddress(pixelReadback)) };
		const uint8_t* center{ pixels + 32 * 256 + 32 * 4 };
		EXPECT_EQ(center[0], 0u) << "B";
		EXPECT_EQ(center[1], 0u) << "G";
		EXPECT_EQ(center[2], 255u) << "R(マテリアル baseColor)";
		const uint8_t* corner{ pixels + 2 * 256 + 2 * 4 };
		EXPECT_EQ(corner[2], 0u) << "背景はクリア値のまま(discard)";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(pixelReadback);
		_device->DestroyBuffer(materialParams);
		_device->DestroyBuffer(readback);
	}

	namespace
	{
		// 風の最大変位の期待値(シェーダ FoliageWindMaxDisplacement を独立に書いたもの。MeshletRevision.md A2)。
		// 幹 0.03 + 枝 0.012 × (1 + 垂れ 0.35) = 0.0462、葉 = 弦の長さ 2·ℓ·sin(min(0.06·A, π/2))。A = 強さ × (1 + |ガスト|)。
		[[nodiscard]] float ExpectedFoliageWindSlack(const float instanceRadius, const float strength, const float gust, const float leafReach)
		{
			if (strength <= 0.0f)
			{
				return 0.0f;
			}
			const float amplitude{ strength * (1.0f + std::fabs(gust)) };
			return 0.0462f * (std::max)(instanceRadius, 1e-3f) * amplitude
				+ 2.0f * leafReach * std::sin((std::min)(0.06f * amplitude, Math::HalfPi));
		}
	}

	/**
	* 植生の風(Foliage.md M4)は頂点を球の外へ動かす = カリングはどの判定でも球を風の最大変位ぶん膨らませる
	* (FoliageWindBoundsSlack。風の強さ・ガストから決まる。MeshletRevision.md A2)。球が視錐台の外へ膨張の半分だけ
	* はみ出した風ありインスタンスは残る(インスタンス単位の判定が膨張を足し忘れると、メッシュレット単位の判定より先に
	* 落としてしまう)。同じ位置の風なしインスタンスは落ちる(テストの前提 = 膨張分だけが差)。無風なら膨張しない。
	* 強い風(旧 = 半径の 8% 固定では足りない設定)では膨張も大きくなる。
	*/
	TEST_F(MeshletVisBufferTest, FoliageWindSlackKeepsInstanceJustOutsideFrustum)
	{
		// outsideRatio = 球が視錐台の外へはみ出す量(半径比)。
		const auto countVisibleInstances = [&](const bool wind, const float strength, const float gust, const float outsideRatio) -> uint32_t
		{
			RenderMeshData meshData{ MakeQuadMesh() };
			if (wind)
			{
				meshData.foliageVertices.resize(meshData.vertices.size()); // 植生ストリームあり = 風ありインスタンス
			}
			BuildMeshlets(meshData);
			StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"WindSlackQuad") };
			_uploads->Flush();

			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			FoliageWindParams windParams{};
			windParams.strength = strength;
			windParams.gust = gust;
			scene.SetFoliageWind(windParams);

			// 平面 x >= r·(1 + outsideRatio) 以外は全受理。球(中心 x = 0・半径 r)は outsideRatio だけ外。
			const Vector3f extent{ (resource.BoundsMax() - resource.BoundsMin()) * 0.5f }; // MeshletScene のインスタンス半径と同じ式
			const float radius{ extent.Length() + resource.BoundsQuantizationSlack() };
			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0f;
			}
			view.frustumPlanes[0][0] = 1.0f;
			view.frustumPlanes[0][3] = -radius * (1.0f + outsideRatio);
			view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
			view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"WindSlackReadback" }) };
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"WindSlackReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess counters{}; };
			graph.AddComputePass<CopyData>(u8"WindSlackCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			uint32_t counters[4]{};
			std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
			meshes.ReleaseMesh(handle);
			_device->DestroyBuffer(readback);
			_device->WaitIdle();
			resource.Destroy(*_device);
			return counters[0]; // 可視インスタンス数
		};
		// 既定の風(強さ 1・ガスト 0.5): 膨張 = 半径の 0.0462 × 1.5 = 6.93%。
		const float defaultRatio{ ExpectedFoliageWindSlack(1.0f, 1.0f, 0.5f, 0.0f) };
		EXPECT_NEAR(defaultRatio, 0.0693f, 1e-4f);
		EXPECT_EQ(countVisibleInstances(false, 1.0f, 0.5f, defaultRatio * 0.5f), 0u) << "前提: 風なしは球の外 = 落ちる";
		EXPECT_EQ(countVisibleInstances(true, 1.0f, 0.5f, defaultRatio * 0.5f), 1u)
			<< "風ありの膨張分の内側なのに落ちた(インスタンス判定が膨張を足していない)";
		EXPECT_EQ(countVisibleInstances(true, 1.0f, 0.5f, defaultRatio * 1.5f), 0u) << "膨張分より外なのに残った(膨張が大きすぎる)";
		// 無風: 風ありのメッシュでも膨張しない。
		EXPECT_EQ(countVisibleInstances(true, 0.0f, 0.5f, defaultRatio * 0.5f), 0u) << "無風なのに膨張している";
		// 強い風(強さ 3・ガスト 1 → 振幅 6): 膨張 = 27.7%。半径の 20% 外でも残る(8% 固定では落ちていた)。
		const float strongRatio{ ExpectedFoliageWindSlack(1.0f, 3.0f, 1.0f, 0.0f) };
		EXPECT_GT(strongRatio, 0.25f);
		EXPECT_EQ(countVisibleInstances(true, 3.0f, 1.0f, 0.20f), 1u) << "強い風の変位が届く範囲なのに落ちた(膨張が風の強さに追従していない)";
	}

	/**
	* 風で動く植生は法錐(backface cone)でカリングしない(MeshletRevision.md A3)。葉は重心まわりに回り幹は倒れるので、
	* 静止時のコーンで裏向きと出ても実際は表を向きうる。片面のクアッドを真裏から見て、風なし = コーンで落ちる(前提)/
	* 風あり = 残る / 風ありのメッシュでも無風 = 落ちる(コーンは有効のまま)を、生存クラスタ数で確かめる。
	*/
	TEST_F(MeshletVisBufferTest, FoliageWindDisablesConeCulling)
	{
		const auto countLiveClusters = [&](const bool wind, const float strength) -> uint32_t
		{
			RenderMeshData meshData{ MakeQuadMesh() };
			if (wind)
			{
				meshData.foliageVertices.resize(meshData.vertices.size());
			}
			BuildMeshlets(meshData);
			EXPECT_EQ(meshData.meshlets.size(), 1u);
			EXPECT_LT(static_cast<int8_t>(meshData.meshlets[0].coneAxisCutoff >> 24), 127) << "前提: クアッドのコーンが有効";
			StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"WindConeQuad") };
			_uploads->Flush();

			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			FoliageWindParams windParams{};
			windParams.strength = strength;
			scene.SetFoliageWind(windParams);

			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0f; // 視錐台は全受理
			}
			view.cameraPos = Vector3f{ 0.0f, 0.0f, 6.0f }; // クアッド(法線 -Z)の真裏

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"WindConeReadback" }) };
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"WindConeReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess counters{}; };
			graph.AddComputePass<CopyData>(u8"WindConeCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			uint32_t counters[4]{};
			std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
			meshes.ReleaseMesh(handle);
			_device->DestroyBuffer(readback);
			_device->WaitIdle();
			resource.Destroy(*_device);
			EXPECT_EQ(counters[0], 1u) << "前提: インスタンスは視錐台の中";
			return counters[2]; // 生存クラスタ数(相1)
		};
		EXPECT_EQ(countLiveClusters(false, 1.0f), 0u) << "前提: 風なしの片面クアッドは真裏からコーンで落ちる";
		EXPECT_EQ(countLiveClusters(true, 1.0f), 1u) << "風で動く植生が静止時のコーンで落とされた";
		EXPECT_EQ(countLiveClusters(true, 0.0f), 0u) << "無風ならコーンは有効のまま";
	}

	/**
	* **鏡映(det < 0)インスタンスの法線は鏡映しない場合と同じ向き**(VisBuffer リゾルブ)。法線は M^-T で変換する。
	* 余因子行列(det·M^-T)をそのまま使うと鏡映で法線が内側を向き、裏から照らされる(glTF NegativeScaleTest の
	* 白い球が暗くなる不具合。GltfFeatureTests.md)。クアッド(法線 -Z = カメラ側)を恒等と X 鏡映で描き、
	* G-Buffer 法線(octahedral R16G16F)の中心画素がビット一致することを確かめる。
	*/
	TEST_F(MeshletVisBufferTest, MirroredInstanceNormalMatchesUnmirrored)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MirroredNormalQuad");
		_uploads->Flush();

		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"MirroredNormalMaterial" }) };
		GpuMaterial material{};
		material.baseColor[0] = 1.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), &material, sizeof(material));

		// CullListsVisibleMeshletAndRasterExecutes と同じ実カメラ相当の viewProj(X 反転を含む)。
		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const auto renderCenterNormal = [&](const Matrix44f& model)
		{
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, model) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0f;
			}
			view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
			view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };
			const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis,
				viewProj, view.cameraPos, MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MirroredNormalReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MirroredNormalReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGTextureSRV normal{};
			};
			graph.AddComputePass<CopyData>(u8"MirroredNormalCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.normal = builder.Read(graph.CreateSRV(gbuffer.normal), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, texture = gbuffer.normal](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(texture), 0, 0); // R16G16F 64px = 行 256 B
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			uint32_t center{ 0 };
			std::memcpy(&center, static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) + 32 * 256 + 32 * 4, sizeof(center));
			meshes.ReleaseMesh(handle);
			_device->DestroyBuffer(readback);
			return center;
		};

		const uint32_t unmirrored{ renderCenterNormal(Matrix44f::Identity) };
		const uint32_t mirrored{ renderCenterNormal(Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		EXPECT_NE(unmirrored, 0u) << "クアッドが描かれていない(中心画素が G-Buffer のクリア値)";
		EXPECT_EQ(mirrored, unmirrored) << "鏡映インスタンスの法線が鏡映しない場合と違う(余因子の符号が反転している)";

		_device->DestroyBuffer(materialParams);
	}

	/** Masked(アルファテスト)の VisBuffer 統合(内容は ExpectMaskedRasterDiscards)。バケット 0。 */
	TEST_F(MeshletVisBufferGbvTest, MaskedRasterDiscardsMaskedTexels)
	{
		ExpectMaskedRasterDiscards(/*paddingBuckets*/ 0);
	}

	/**
	* マスク経路(メッシュレットのマスクラスタ)へ頂点カラー / UV1 が届く(VertexColorUv1.md §3.2)。
	* 頂点 α = 左半分 1 / 右半分 0、uv1.y = 1(全頂点)。検証材は α > 0.5 かつ uv1.y > 0.5 だけ残す
	* = 左は描かれ、右は落ちる。色が届かない(白)と右も残り、UV1 が届かない(UV0 = 0)と左も落ちる。
	*/
	TEST_F(MeshletVisBufferTest, MaskedRasterReadsVertexColorAndUv1)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		for (const StaticMeshVertex& vertex : meshData.vertices)
		{
			StaticMeshVertexAttributes attributes{};
			// クアッドの x = -0.5 側の頂点 α = 1、+0.5 側 = 0(X ミラーのカメラでは画面右 = x が負)。
			attributes.color0[3] = vertex.position[0] < 0.0f ? 255 : 0;
			attributes.uv1[0] = 0.0f;
			attributes.uv1[1] = 1.0f;
			meshData.vertexAttributes.push_back(attributes);
		}
		meshData.vertexAttributeFlags = kMeshVertexAttributeAll;
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferVertexAttributeMaskQuad");
		_uploads->Flush();

		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };
		MeshMaterialBinding binding{ MakeDefaultBinding() };
		binding.masked = true;
		binding.visBufferMaskPipeline = _materialShaders->GetOrCreate(
			"visbuffer-vertex-attribute-mask-test",
			_shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterVertexAttributeMaskTest"),
			MaterialVertexPath::VisBufferMask);
		ASSERT_TRUE(binding.visBufferMaskPipeline.IsValid());
		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"VertexAttributeMaskParams" }) };
		std::memset(_device->GetMappedAddress(materialParams), 0, 16);
		const std::vector<uint32_t> payloads{ RenderQuadPayloads(binding, viewProj,
			Vector3f{ 0.0f, 0.0f, -2.0f }, 0, _device->GetSrvIndex(materialParams)) };
		_device->DestroyBuffer(materialParams);
		// px40 → pos.x = -0.25 → α = 0.75 = 残る。px24 → pos.x = 0.25 → α = 0.25 = 落ちる。
		EXPECT_NE(payloads[32 * 64 + 40], 0u) << "α > 0.5 かつ uv1.y > 0.5 の側が描かれない(UV1 がマスクへ届いていない?)";
		EXPECT_EQ(payloads[32 * 64 + 24], 0u) << "α < 0.5 の側が残った(頂点カラーがマスクへ届いていない?)";
	}

	/**
	* バケット数に上限が無いことの回帰網: masked マテリアルのバケットを 40 番台へ押し出しても
	* opaque uber は描かず、マスク評価 dispatch が discard する(かつては 32bit バケットマスクで
	* バケット 32 以降が黙って opaque 扱い = マスク無視で全面が描かれた)。
	*/
	TEST_F(MeshletVisBufferTest, MaskedRasterBeyond32Buckets)
	{
		ExpectMaskedRasterDiscards(/*paddingBuckets*/ 40);
	}

	/**
	* TwoSided(Foliage.md M1)の VisBuffer 統合: 裏から見たクアッドを片面では描かず(対照)、TwoSided では描く。
	* カメラはクアッドの裏(+Z 側)で、viewProj は恒等(= 画面上の巻き順も裏)。backface cone カリングと
	* ラスタの cull Back の両方を通る = 「cone が TwoSided クラスタを落とさない」と「cull None の別 dispatch が描く」
	* を同時に主張する。バケット 0 と 40 番台(かつての 32bit バケットマスクの外)の両方で確かめる。
	*/
	TEST_F(MeshletVisBufferTest, TwoSidedRastersBackFaces)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferTwoSidedQuad");
		_uploads->Flush();

		for (const uint32_t padding : { 0u, 40u })
		{
			SCOPED_TRACE(padding);
			const std::vector<uint32_t> hidden{ RenderQuadPayloads(MakeDefaultBinding(), Matrix44f::Identity,
				Vector3f{ 0.0f, 0.0f, 2.0f }, padding) };
			ASSERT_FALSE(hidden.empty());
			EXPECT_EQ(hidden[32 * 64 + 32], 0u) << "片面は裏から見ると描かれない(対照 = テストの前提)";

			MeshMaterialBinding twoSided{ MakeDefaultBinding() };
			twoSided.twoSided = true;
			const std::vector<uint32_t> shown{ RenderQuadPayloads(twoSided, Matrix44f::Identity,
				Vector3f{ 0.0f, 0.0f, 2.0f }, padding) };
			ASSERT_FALSE(shown.empty());
			EXPECT_NE(shown[32 * 64 + 32], 0u) << "TwoSided は裏から見ても描かれる";
			EXPECT_EQ(shown[2 * 64 + 2], 0u) << "背景はクリア値のまま";
		}
	}

	namespace
	{
		// x で 3 つの帯に分けたクアッド(z = 0.5、幾何法線 -Z)。帯 k(x = -0.5 + k/3 .. )は slot k の 2 三角形・頂点 4 つ(帯ごとに別の頂点)。
		// uv.x は帯の中で 0..1(Masked の検証材は uv.x >= 0.5 を落とす = 帯の半分)。multiMaterial = true なら 1 クラスタ・範囲表 3 つ
		// (MeshletMultiMaterialClusters.md F1 / F2 の形を手書き。§4.3)、false なら帯ごとに 1 クラスタ(単一材質 = 対照)。DAG は持たない。
		RenderMeshData MakeThreeRangeQuad(const bool multiMaterial)
		{
			RenderMeshData mesh{};
			for (uint32_t k = 0; k < 3; ++k)
			{
				const float x0{ -0.5f + static_cast<float>(k) / 3.0f };
				const float x1{ x0 + 1.0f / 3.0f };
				const float corners[4][3]{ { x0, -0.5f, 0.0f }, { x1, -0.5f, 1.0f }, { x0, 0.5f, 0.0f }, { x1, 0.5f, 1.0f } }; // x, y, uv.x
				for (const auto& c : corners)
				{
					StaticMeshVertex v{};
					v.position[0] = c[0];
					v.position[1] = c[1];
					v.position[2] = 0.5f;
					v.normal[2] = -1.0f;
					v.uv[0] = c[2];
					v.uv[1] = c[1] + 0.5f;
					mesh.vertices.push_back(v);
				}
				const uint32_t b{ k * 4 };
				mesh.indices.insert(mesh.indices.end(), { b + 0, b + 2, b + 1, b + 1, b + 2, b + 3 });
				mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = k * 6, .indexCount = 6, .materialSlot = k });
			}
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.5f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
			const auto emit = [&](const uint32_t firstVertex, const uint32_t vertexCount, const uint32_t firstTriangle, const uint32_t triangleCount,
				const uint32_t slotField)
			{
				StaticMeshMeshlet meshlet{};
				meshlet.center[2] = 0.5f;
				meshlet.radius = 0.75f;
				meshlet.coneAxisCutoff = 127u << 24; // cone 無効(常に可視)
				meshlet.vertexOffset = static_cast<uint32_t>(mesh.meshletVertices.size());
				meshlet.triangleOffset = static_cast<uint32_t>(mesh.meshletTriangles.size());
				meshlet.counts = vertexCount | triangleCount << 8 | slotField << 16;
				for (uint32_t v = 0; v < vertexCount; ++v)
				{
					mesh.meshletVertices.push_back(firstVertex + v);
				}
				for (uint32_t t = firstTriangle; t < firstTriangle + triangleCount; ++t)
				{
					const uint32_t a{ mesh.indices[t * 3] - firstVertex }, b{ mesh.indices[t * 3 + 1] - firstVertex }, c{ mesh.indices[t * 3 + 2] - firstVertex };
					mesh.meshletTriangles.push_back(a | b << 8 | c << 16);
				}
				mesh.meshlets.push_back(meshlet);
			};
			if (multiMaterial)
			{
				emit(0, 12, 0, 6, kMeshletMultiMaterialTag | 3u);
				for (uint32_t k = 0; k < 3; ++k)
				{
					mesh.meshletTriangles.push_back(PackMeshletMaterialRange({ k, k * 2, 2 }));
				}
			}
			else
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					emit(k * 4, 4, k * 2, 2, k);
				}
			}
			mesh.meshletLods.push_back(StaticMeshMeshletLod{ .meshletOffset = 0, .meshletCount = static_cast<uint32_t>(mesh.meshlets.size()) });
			return mesh;
		}
	}

	/**
	* 多材質クラスタ(MeshletMultiMaterialClusters.md R3 / R4 / R5 / R6。§4.2 T11 / T12): 1 クラスタ = 3 範囲 {slot 0 不透明片面, slot 1 Masked, slot 2 両面}
	* を描き、(a) HW の不透明 / 両面 / Masked の dispatch で各範囲がちょうど 1 回・自分の帯にだけ描かれ(payload の三角形番号 = 元の番号)、
	* 被覆は「帯ごとの単一材質クラスタ 3 つ」と画素一致する、(b) 裏から見ると両面の範囲だけ残る、(c) 全 SW ラスタは Masked の範囲を描かず
	* (HW のバケット毎 dispatch の担当)、不透明・両面の範囲は HW とビット一致する。
	*/
	TEST_F(MeshletVisBufferGbvTest, MultiMaterialClusterRastersEachRangeOnce)
	{
		constexpr uint32_t kSize{ 64 };
		MeshMaterialBinding opaque{ MakeDefaultBinding() };
		MeshMaterialBinding masked{ MakeDefaultBinding() };
		masked.masked = true;
		masked.visBufferMaskPipeline = _materialShaders->GetOrCreate("multi-material-masked-test",
			_shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest"), MaterialVertexPath::VisBufferMask);
		ASSERT_TRUE(masked.visBufferMaskPipeline.IsValid());
		MeshMaterialBinding twoSided{ MakeDefaultBinding() };
		twoSided.twoSided = true;
		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"MultiMaterialMaskParams" }) };
		std::memset(_device->GetMappedAddress(materialParams), 0, 16);

		struct Frame final
		{
			std::vector<uint32_t> hw{};
			std::vector<uint32_t> sw{};
		};
		// 1 回描く(HW = 不透明 + 両面 + Masked の dispatch、SW = 全 SW ラスタ)。
		const auto render = [&](const RenderMeshData& meshData, const Matrix44f& viewProj, const Vector3f& cameraPos)
		{
			StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MultiMaterialQuad") };
			_uploads->Flush();
			Frame frame{};
			{ // シーン・グラフは resource より先に壊す
				MeshFeature meshes{ *_device };
				const MeshHandle handle{ meshes.AcquireMesh(resource, { opaque, masked, twoSided }, Matrix44f::Identity) };
				MeshletScene scene{ *_device };
				scene.Update(meshes);
				MeshletCullViewParams view{};
				for (float(&plane)[4] : view.frustumPlanes)
				{
					plane[3] = 1.0f;
				}
				view.cameraPos = cameraPos;
				MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
				VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
				VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
				RenderGraph graph{ *_device, *_pool };
				const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
				const VisBufferOutput hwVis{ hwRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj, false,
					MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };
				const bool sw{ _device->SupportsInt64Atomics() };
				const VisBufferOutput swVis{ sw ? swRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj) : VisBufferOutput{} };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kSize * 256 * 2,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MultiMaterialReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MultiMaterialReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kSize * 256 * 2, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { RGTextureSRV hw{}; RGTextureSRV sw{}; };
				graph.AddComputePass<CopyData>(u8"MultiMaterialCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.hw = builder.Read(graph.CreateSRV(hwVis.visBuffer), rhi::PipelineAccess::CopySrc);
						if (sw)
						{
							data.sw = builder.Read(graph.CreateSRV(swVis.visBuffer), rhi::PipelineAccess::CopySrc);
						}
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, sw, hwTex = hwVis.visBuffer, swTex = swVis.visBuffer](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(hwTex), 0, 0);
						if (sw)
						{
							ctx.CopyTextureToBuffer(readback, kSize * 256, registry.GetTexture(swTex), 0, 0);
						}
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				frame.hw.resize(size_t{ kSize } * kSize);
				frame.sw.resize(size_t{ kSize } * kSize);
				const auto* rows{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kSize; ++y)
				{
					std::memcpy(frame.hw.data() + size_t{ y } * kSize, rows + size_t{ y } * 256, kSize * 4);
					if (sw)
					{
						std::memcpy(frame.sw.data() + size_t{ y } * kSize, rows + kSize * 256 + size_t{ y } * 256, kSize * 4);
					}
				}
				meshes.ReleaseMesh(handle);
				_device->WaitIdle();
				_device->DestroyBuffer(readback);
			}
			resource.Destroy(*_device);
			return frame;
		};
		// 画素の中心の物体の x(viewProj の x 係数 = ±1 の正射影)→ 帯。帯の境界(x = ±1/6)は画素中心に乗らない。
		const auto stripOf = [&](const uint32_t pixel, const float xSign)
		{
			const float ndcX{ (static_cast<float>(pixel % kSize) + 0.5f) / (kSize * 0.5f) - 1.0f };
			const float x{ ndcX * xSign };
			return x < -1.0f / 6.0f ? 0u : (x < 1.0f / 6.0f ? 1u : 2u);
		};
		const RenderMeshData multi{ MakeThreeRangeQuad(true) };
		const RenderMeshData reference{ MakeThreeRangeQuad(false) };
		{
			std::string error{};
			ASSERT_TRUE(ValidateMeshletMaterialTables(Span<const StaticMeshMeshlet>{ multi.meshlets.data(), multi.meshlets.size() },
				Span<const uint32_t>{ multi.meshletTriangles.data(), multi.meshletTriangles.size() }, 0, 2, &error)) << "前提: 手書きの表が正しい " << error;
		}

		// (a) 正面(X ミラー = 実カメラと同じスクリーン巻き方向)。
		{
			const Matrix44f front{ Matrix44f::FromScaleRotationTranslation(Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{}) };
			const Frame m{ render(multi, front, Vector3f{ 0.0f, 0.0f, -2.0f }) };
			const Frame r{ render(reference, front, Vector3f{ 0.0f, 0.0f, -2.0f }) };
			std::array<uint32_t, 3> coverage{};
			uint32_t wrongStrip{ 0 };
			uint32_t coverageMismatch{ 0 };
			for (uint32_t i = 0; i < kSize * kSize; ++i)
			{
				coverageMismatch += (m.hw[i] != 0) != (r.hw[i] != 0) ? 1u : 0u;
				if (m.hw[i] == 0)
				{
					continue;
				}
				const uint32_t triangle{ (m.hw[i] - 1) & 0x7Fu };
				ASSERT_LT(triangle, 6u);
				++coverage[triangle / 2];
				wrongStrip += triangle / 2 != stripOf(i, -1.0f) ? 1u : 0u;
			}
			std::printf("[multimat] front coverage %u %u %u\n", coverage[0], coverage[1], coverage[2]);
			EXPECT_GT(coverage[0], 0u) << "不透明の範囲が描かれない";
			EXPECT_GT(coverage[2], 0u) << "両面の範囲が描かれない(両面の dispatch が範囲を採らない)";
			EXPECT_GT(coverage[1], 0u) << "Masked の範囲が描かれない";
			EXPECT_LT(coverage[1] * 4, coverage[0] * 3) << "Masked の範囲が落とされていない(不透明の dispatch が描いた?)";
			EXPECT_EQ(wrongStrip, 0u) << "payload の三角形番号が範囲の三角形と合わない(詰めた番号を書いた?)";
			EXPECT_EQ(coverageMismatch, 0u) << "被覆が帯ごとの単一材質クラスタと違う";
			if (_device->SupportsInt64Atomics())
			{
				uint32_t swMasked{ 0 };
				uint32_t swMismatch{ 0 };
				for (uint32_t i = 0; i < kSize * kSize; ++i)
				{
					const bool maskedStrip{ stripOf(i, -1.0f) == 1u };
					swMasked += maskedStrip && m.sw[i] != 0 ? 1u : 0u;
					swMismatch += !maskedStrip && m.sw[i] != m.hw[i] ? 1u : 0u;
				}
				EXPECT_EQ(swMasked, 0u) << "SW が Masked の範囲を描いた";
				EXPECT_EQ(swMismatch, 0u) << "SW の不透明・両面の範囲が HW と一致しない(三角形ごとの TwoSided)";
			}
		}
		// (b) 裏(恒等 = 画面上の巻き順も裏)。両面の範囲だけが残る。
		{
			const Frame m{ render(multi, Matrix44f::Identity, Vector3f{ 0.0f, 0.0f, 2.0f }) };
			std::array<uint32_t, 3> coverage{};
			uint32_t wrongStrip{ 0 };
			for (uint32_t i = 0; i < kSize * kSize; ++i)
			{
				if (m.hw[i] == 0)
				{
					continue;
				}
				const uint32_t triangle{ (m.hw[i] - 1) & 0x7Fu };
				++coverage[(std::min)(triangle / 2, 2u)];
				wrongStrip += triangle / 2 != stripOf(i, 1.0f) ? 1u : 0u;
			}
			EXPECT_EQ(coverage[0], 0u) << "片面の範囲が裏から描かれた";
			EXPECT_EQ(coverage[1], 0u) << "片面の Masked の範囲が裏から描かれた";
			EXPECT_GT(coverage[2], 0u) << "両面の範囲が裏から描かれない(カリングが多材質クラスタを落とした?)";
			EXPECT_EQ(wrongStrip, 0u);
			if (_device->SupportsInt64Atomics())
			{
				EXPECT_EQ(m.sw, m.hw) << "裏の SW が HW と一致しない(三角形ごとの TwoSided)";
			}
		}
		_device->DestroyBuffer(materialParams);
	}

	/**
	* **スロット 1 以降を通す回帰網**(メッシュレットが 2 個以上あるケース)。
	*
	* かつてのラスタは「1 スロット = 1 DrawIndirect コマンド」でスロット番号を StartVertexLocation に焼き、
	* VS が `slot = SV_VertexID / 372` で復元していたが、**SV_VertexID は StartVertexLocation を含まない**ため
	* 全コマンドがスロット 0 を描いていた(絵は「メッシュレット 1 個」)。当時のテストはインスタンス 1 個
	* = スロット 0 しか通しておらず、この前提を一度も検証していなかった。
	*
	* 現在は 1 グループ = 1 メッシュレットのメッシュシェーダで、スロット番号は SV_GroupID がそのまま与える。
	* 左右に離した 2 インスタンス(各 1 メッシュレット)を描き、VisBuffer に **スロット 0 と 1 の payload が
	* 両方現れること**を主張する ── 「メッシュレットが全部出る」ことの最小の証明。
	*/
	TEST_F(MeshletVisBufferTest, MeshRasterEmitsEveryVisibleMeshlet)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferSlotQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		// viewProj は X ミラーのみ(実カメラと同じ巻き方向 = back cull を通す)。w = 1 の相似変換なので
		// NDC x = -world x。左右に ±0.6 ずらした 2 枚のクアッドは画面の左半分/右半分に分かれる。
		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const auto translation = [](const float x)
		{
			return Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ x, 0.0f, 0.0f });
		};

		MeshFeature meshes{ *_device };
		const MeshHandle first{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, translation(-0.6f)) };
		const MeshHandle second{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, translation(0.6f)) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 2u);
		ASSERT_EQ(scene.VisibleMeshletCapacity(), 2u);

		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f; // 全受理
		}
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		ASSERT_EQ(outputs.capacity, 2u);
		const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };

		// drawArgs 2 コマンド(32B)+ VisBuffer 画素(64x64 R32_UINT。行ピッチ 256B = ちょうど 64 画素)。
		const rhi::BufferHandle argsReadback{ _device->CreateBuffer({ .sizeInBytes = 32,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SlotArgsReadback" }) };
		const rhi::BufferHandle pixelReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SlotPixelReadback" }) };
		const RGBufferHandle argsHandle{ graph.ImportBuffer(u8"SlotArgsReadback", argsReadback,
			rhi::BufferDesc{ .sizeInBytes = 32, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };

		struct SlotReadbackPassData
		{
			RGBufferReadAccess drawArgs{};
			RGBufferReadAccess counters{};
			RGTextureSRV visBuffer{};
		};
		graph.AddComputePass<SlotReadbackPassData>(u8"SlotReadbackCopy",
			[&](ComputePassBuilder& builder, SlotReadbackPassData& data)
			{
				data.drawArgs = builder.Read(outputs.meshDispatchArgs, rhi::PipelineAccess::CopySrc);
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				data.visBuffer = builder.Read(graph.CreateSRV(vis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(argsHandle, rhi::PipelineAccess::CopyDst);
			},
			[argsReadback, pixelReadback, texture = vis.visBuffer](
				const RenderGraphRegistry& registry, const SlotReadbackPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(argsReadback, 0, registry.GetBuffer(data.drawArgs), 0, 16);  // 単一コマンド
				ctx.CopyBuffer(argsReadback, 16, registry.GetBuffer(data.counters), 0, 16);
				ctx.CopyTextureToBuffer(pixelReadback, 0, registry.GetTexture(texture), 0, 0);
			});

		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		uint32_t args[8]{};
		std::memcpy(args, _device->GetMappedAddress(argsReadback), sizeof(args));
		// 単一コマンドの DispatchMesh: グループ数 = 合計スロット数(1 グループ = 1 メッシュレット)。
		EXPECT_EQ(args[0], 2u) << "DispatchMesh のグループ数 X(= 合計スロット数)";
		EXPECT_EQ(args[1], 1u) << "グループ数 Y";
		EXPECT_EQ(args[2], 1u) << "グループ数 Z";
		EXPECT_EQ(args[4], 2u) << "可視インスタンス数";
		EXPECT_EQ(args[5], 2u) << "合計スロット数";

		// VisBuffer の payload をスキャンし、**両方のスロットが現れる**ことを主張する。
		const auto* pixels{ static_cast<const uint32_t*>(_device->GetMappedAddress(pixelReadback)) };
		bool sawSlot0{ false };
		bool sawSlot1{ false };
		for (uint32_t y{ 0 }; y < 64; ++y)
		{
			for (uint32_t x{ 0 }; x < 64; ++x)
			{
				const uint32_t payload{ pixels[y * 64 + x] };
				if (payload == 0)
				{
					continue; // クリア値 = 幾何なし
				}
				const uint32_t slot{ (payload - 1) >> 7 };
				ASSERT_LT(slot, 2u) << "payload が範囲外のスロットを指している";
				sawSlot0 = sawSlot0 || (slot == 0);
				sawSlot1 = sawSlot1 || (slot == 1);
			}
		}
		EXPECT_TRUE(sawSlot0) << "slot0 のメッシュレットが VisBuffer に無い";
		EXPECT_TRUE(sawSlot1)
			<< "slot1 のメッシュレットが VisBuffer に無い = 一部のグループしか描いていない"
			<< "(スロット番号の復元、または DispatchMesh のグループ数が壊れている)";

		meshes.ReleaseMesh(second);
		meshes.ReleaseMesh(first);
		_device->DestroyBuffer(pixelReadback);
		_device->DestroyBuffer(argsReadback);
	}

	/**
	* **SW ラスタ(Nanite 型)が全メッシュレットを出す**(HW の MeshRasterEmitsEveryVisibleMeshlet と対の証明)。
	* 同じ 2 インスタンス(スロット 0/1)を SW ラスタ(64bit アトミック)→ materialize で R32_UINT VisBuffer へ
	* 展開し、両スロットの payload が現れることを主張する。Int64Atomics 非対応 GPU は SKIP(HW のみの契約)。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterEmitsEveryVisibleMeshlet)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応(SW ラスタは HW のみへフォールバック)。";
		}
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferSwSlotQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const auto translation = [](const float x)
		{
			return Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ x, 0.0f, 0.0f });
		};

		MeshFeature meshes{ *_device };
		const MeshHandle first{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, translation(-0.6f)) };
		const MeshHandle second{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, translation(0.6f)) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 2u);
		ASSERT_EQ(scene.VisibleMeshletCapacity(), 2u);

		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f; // 全受理
		}
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		ASSERT_EQ(outputs.capacity, 2u);
		const VisBufferOutput vis{ swRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		ASSERT_TRUE(vis.visBuffer.IsValid());

		const rhi::BufferHandle pixelReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwSlotPixelReadback" }) };
		// readback を graph へ import して Write を宣言する(= コピーパスの root。宣言しないと出力なしで
		// パスごとカリングされ、上流の SW ラスタもろとも実行されない)。
		const RGBufferHandle pixelHandle{ graph.ImportBuffer(u8"SwSlotPixelReadback", pixelReadback,
			rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct SwCopyPassData { RGTextureSRV visBuffer{}; };
		graph.AddComputePass<SwCopyPassData>(u8"SwSlotReadbackCopy",
			[&](ComputePassBuilder& builder, SwCopyPassData& data)
			{
				data.visBuffer = builder.Read(graph.CreateSRV(vis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(pixelHandle, rhi::PipelineAccess::CopyDst);
			},
			[pixelReadback, texture = vis.visBuffer](
				const RenderGraphRegistry& registry, const SwCopyPassData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(pixelReadback, 0, registry.GetTexture(texture), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* pixels{ static_cast<const uint32_t*>(_device->GetMappedAddress(pixelReadback)) };
		bool sawSlot0{ false };
		bool sawSlot1{ false };
		for (uint32_t y{ 0 }; y < 64; ++y)
		{
			for (uint32_t x{ 0 }; x < 64; ++x)
			{
				const uint32_t payload{ pixels[y * 64 + x] };
				if (payload == 0) { continue; }
				const uint32_t slot{ (payload - 1) >> 7 };
				ASSERT_LT(slot, 2u) << "SW payload が範囲外のスロットを指している";
				sawSlot0 = sawSlot0 || (slot == 0);
				sawSlot1 = sawSlot1 || (slot == 1);
			}
		}
		EXPECT_TRUE(sawSlot0) << "SW: slot0 のメッシュレットが VisBuffer に無い";
		EXPECT_TRUE(sawSlot1) << "SW: slot1 のメッシュレットが VisBuffer に無い(SW ラスタが一部しか描いていない)";

		meshes.ReleaseMesh(second);
		meshes.ReleaseMesh(first);
		_device->DestroyBuffer(pixelReadback);
	}

	/**
	* **SW と HW が同じ絵を出す**(凍結契約の回帰網)。同一シーンを HW(メッシュシェーダ)と SW(64bit アトミック)で
	* 描き、materialize 後の R32_UINT VisBuffer を比較する。ラスタルールの差で境界 1px はカバレッジが揺れ得るので、
	* 「両方が被覆した画素では payload が完全一致」+「被覆画素数がほぼ一致」を主張する(slot エンコードは共通)。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterMatchesHwRaster)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferSwVsHwQuad");
		_uploads->Flush();

		// 実運用相当のパースペクティブ(HW テストと同じ規約)。中央に 1 枚のクアッド。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * 64.0f * m[5];
		view.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		const VisBufferOutput hwVis{ hwRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		const VisBufferOutput swVis{ swRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };

		const rhi::BufferHandle hwReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HwVisReadback" }) };
		const rhi::BufferHandle swReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwVisReadback" }) };
		// 両 readback を import + Write 宣言(コピーパスの root。宣言しないとパスごとカリングされ、
		// 上流の HW/SW ラスタも実行されない)。
		const auto importReadback = [&](const char8_t* name, rhi::BufferHandle buffer)
		{
			return graph.ImportBuffer(name, buffer,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
		};
		const RGBufferHandle hwHandle{ importReadback(u8"HwVisReadback", hwReadback) };
		const RGBufferHandle swHandle{ importReadback(u8"SwVisReadback", swReadback) };
		struct CmpCopyPassData { RGTextureSRV hw{}; RGTextureSRV sw{}; };
		graph.AddComputePass<CmpCopyPassData>(u8"SwVsHwReadbackCopy",
			[&](ComputePassBuilder& builder, CmpCopyPassData& data)
			{
				data.hw = builder.Read(graph.CreateSRV(hwVis.visBuffer), rhi::PipelineAccess::CopySrc);
				data.sw = builder.Read(graph.CreateSRV(swVis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(hwHandle, rhi::PipelineAccess::CopyDst);
				(void)builder.Write(swHandle, rhi::PipelineAccess::CopyDst);
			},
			[hwReadback, swReadback, hwTex = hwVis.visBuffer, swTex = swVis.visBuffer](
				const RenderGraphRegistry& registry, const CmpCopyPassData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(hwReadback, 0, registry.GetTexture(hwTex), 0, 0);
				ctx.CopyTextureToBuffer(swReadback, 0, registry.GetTexture(swTex), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* hw{ static_cast<const uint32_t*>(_device->GetMappedAddress(hwReadback)) };
		const auto* sw{ static_cast<const uint32_t*>(_device->GetMappedAddress(swReadback)) };
		uint32_t hwCovered{ 0 };
		uint32_t swCovered{ 0 };
		uint32_t bothCovered{ 0 };
		uint32_t slotMismatch{ 0 };
		uint32_t triMismatch{ 0 };
		for (uint32_t i{ 0 }; i < 64 * 64; ++i)
		{
			const bool h{ hw[i] != 0 };
			const bool s{ sw[i] != 0 };
			hwCovered += h ? 1u : 0u;
			swCovered += s ? 1u : 0u;
			if (h && s)
			{
				++bothCovered;
				const uint32_t hwSlot{ (hw[i] - 1) >> 7 };
				const uint32_t swSlot{ (sw[i] - 1) >> 7 };
				if (hwSlot != swSlot) { ++slotMismatch; }
				else if (hw[i] != sw[i]) { ++triMismatch; }
			}
		}
		ASSERT_GT(hwCovered, 0u) << "HW が 1 画素も描いていない(テスト前提が崩れている)";
		ASSERT_GT(swCovered, 0u) << "SW が 1 画素も描いていない";
		// 共被覆画素で **slot(= メッシュレット identity)は完全一致**(凍結契約: 同じ slot エンコードを書く)。
		EXPECT_EQ(slotMismatch, 0u) << "SW と HW で共被覆画素の slot が食い違う(メッシュレット identity 不一致)";
		// SW は HW と同じ top-left 規則+nearest-even 丸め(round())なので三角形 index も完全一致を要求。
		// (注: clip→device 変換の float 精度は D3D 仕様に未規定(GDC2026 Anvil p62)なので、別 GPU で
		// ごく少数の境界画素差が出たらそれが原因 — その時はこの主張を「≦数画素」へ緩めてよい。)
		EXPECT_EQ(triMismatch, 0u)
			<< "同 slot 内の三角形差(tri=" << triMismatch << " both=" << bothCovered << ")";
		// カバレッジも完全一致(fill 規則と丸めを HW に揃えた効果の主張)。
		EXPECT_EQ(hwCovered, swCovered) << "SW/HW のカバレッジ不一致(hw=" << hwCovered << " sw=" << swCovered << ")";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(swReadback);
		_device->DestroyBuffer(hwReadback);
	}

	/**
	* SW ラスタの早道(頂点ごとに 1 回投影した結果を使い、near クリップを通さない。Docs/Design/MeshletRevision.md B4-c)は、
	* 従来の経路(全三角形を near クリップ → 投影)と**ビット一致**する。同じカリング結果を 2 つの経路で全 SW ラスタし、
	* payload(R32_UINT)と深度(D32)の両方をバイト比較する。場面には次を全部入れる:
	*  - 小さい三角形(画面奥の板の束)・画素より小さい三角形(さらに奥)
	*  - 広がりが 128 画素を超える三角形(大きいクアッド = 面積を 64bit で計算する側)
	*  - near 平面をまたぐ三角形(傾けて視点へ寄せた板 = 早道を通らない側と、同じクラスタの中で早道を通る三角形の混在)
	*/
	TEST_F(MeshletVisBufferTest, SwRasterFastPathMatchesClipPathBitExactly)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData gridData{ MakeBumpyGrid(48) };
		BuildMeshlets(gridData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"SwFastPathGrid");
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"SwFastPathQuad") };
		_uploads->Flush();

		constexpr uint32_t kSize{ 256 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const auto add = [&](StaticMeshRenderResource& resource, const Vector3f scale, const Quaternion rotation, const Vector3f position)
		{
			handles.push_back(meshes.AcquireMesh(resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(scale, rotation, position)));
		};
		add(quadResource, Vector3f{ 16.0f, 16.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 9.0f });      // 大きい三角形(いちばん奥の背景)
		add(_resource, Vector3f{ 0.6f, 0.6f, 0.6f }, Quaternion::Identity, Vector3f{ -0.9f, 0.6f, 2.0f });          // 小さい三角形
		add(_resource, Vector3f{ 0.15f, 0.15f, 0.15f }, Quaternion::Identity, Vector3f{ 0.8f, 0.7f, 4.0f });         // 画素より小さい三角形
		add(_resource, Vector3f{ 0.5f, 0.5f, 0.5f }, Quaternion::FromRotationX(1.22f), Vector3f{ 0.0f, -0.3f, -1.9f }); // near をまたぐ
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 4u);

		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0e9f; // 全受理(near をまたぐクラスタを視錐台カリングで落とさない)
		}
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		view.coneCullEnabled = false;
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
		view.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass fastRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass clipRaster{ *_device, *_shaders, *_psoCache };
		clipRaster.SetForceClipPathForTests(true);
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		const VisBufferOutput fastVis{ fastRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj) };
		const VisBufferOutput clipVis{ clipRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj) };

		// [早道 payload | 早道 深度 | 従来 payload | 従来 深度](どれも 256x256・4B/画素 = 行 1024B)。
		constexpr uint64_t kImageBytes{ uint64_t{ kSize } * kSize * 4 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes * 4,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwFastPathReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SwFastPathReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kImageBytes * 4, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { RGTextureSRV textures[4]{}; };
		const RGTextureHandle textures[4]{ fastVis.visBuffer, fastVis.depth, clipVis.visBuffer, clipVis.depth };
		graph.AddComputePass<CopyData>(u8"SwFastPathCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (uint32_t i = 0; i < 4; ++i)
				{
					data.textures[i] = builder.Read(graph.CreateSRV(textures[i]), rhi::PipelineAccess::CopySrc);
				}
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, kImageBytes, t0 = textures[0], t1 = textures[1], t2 = textures[2], t3 = textures[3]](
				const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(readback, kImageBytes * 0, registry.GetTexture(t0), 0, 0);
				ctx.CopyTextureToBuffer(readback, kImageBytes * 1, registry.GetTexture(t1), 0, 0);
				ctx.CopyTextureToBuffer(readback, kImageBytes * 2, registry.GetTexture(t2), 0, 0);
				ctx.CopyTextureToBuffer(readback, kImageBytes * 3, registry.GetTexture(t3), 0, 0);
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* payload{ reinterpret_cast<const uint32_t*>(bytes) };
		uint32_t covered{ 0 };
		for (uint32_t i = 0; i < kSize * kSize; ++i)
		{
			covered += payload[i] != 0 ? 1u : 0u;
		}
		EXPECT_GT(covered, kSize * kSize * 9u / 10u) << "前提: 背景の大きいクアッドが画面のほぼ全体を覆っている";
		// 前提: 背景のクアッド以外のクラスタ(板の束・near をまたぐ板)も十分な画素を占めている。
		const uint32_t backgroundSlot{ (payload[kSize * 8 + 8] - 1) >> 7 }; // 左上の隅 = 背景だけが見える
		uint32_t nonBackground{ 0 };
		for (uint32_t i = 0; i < kSize * kSize; ++i)
		{
			nonBackground += (payload[i] != 0 && ((payload[i] - 1) >> 7) != backgroundSlot) ? 1u : 0u;
		}
		EXPECT_GT(nonBackground, 2000u) << "前提: 板(小さい三角形・near をまたぐ板)が描かれている";

		EXPECT_EQ(0, std::memcmp(bytes, bytes + kImageBytes * 2, kImageBytes))
			<< "payload が早道と従来の経路で一致しない";
		EXPECT_EQ(0, std::memcmp(bytes + kImageBytes, bytes + kImageBytes * 3, kImageBytes))
			<< "深度が早道と従来の経路でビット一致しない";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
		_device->WaitIdle();
		quadResource.Destroy(*_device);
	}

	/**
	* **Stage2 ハイブリッド SW/HW ラスタ**(`r.VisBuffer.SwRaster 2`)。閾値でクラスタを HW(大)/ SW(小)へ
	* 分類し、SW 分を `AddMergePass` で HW ターゲットへ深度テスト Greater でマージ追記する。ここでは閾値を
	* 巨大にして全クラスタを **SW 側 = 新規マージ経路**へ落とし、結果が純 HW ラスタと一致する(= 各クラスタ
	* 1 回描き・slot identity 保存・カバレッジ一致)ことを実 GPU で主張する。SW 未書き画素は discard で保持。
	*/
	TEST_F(MeshletVisBufferGbvTest, HybridRasterMergesSmallClustersMatchingHw)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferHybridQuad");
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * 64.0f * m[5];
		view.lodPixelThreshold = 0.0f;

		// 閾値を巨大に = 投影半径 < 閾値なので全クラスタが「小」= SW へ。分類は**カリングが slotClass へ
		// 1回だけ書く**(両ラスタは読むだけ)。HW は全スキップ(空ターゲット)、SW マージが実際の絵を描く
		// = 新規マージ経路を全面的に踏む。
		view.swPixelThreshold = 1.0e6f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		// 基準: 純 HW(useHybridClass=false = slotClass を読まず全 HW)。
		const VisBufferOutput hwVis{ hwRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		// ハイブリッド: HW は slotClass の SW スロットをスキップ → SW マージで追記。
		const VisBufferOutput hybridVis{ hwRaster.AddPass(graph, 64, 64, scene, outputs, viewProj, true) };
		swRaster.AddMergePass(graph, 64, 64, scene, outputs, viewProj, hybridVis);

		const rhi::BufferHandle hwReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HwVisReadback" }) };
		const rhi::BufferHandle hyReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HybridVisReadback" }) };
		const auto importReadback = [&](const char8_t* name, rhi::BufferHandle buffer)
		{
			return graph.ImportBuffer(name, buffer,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
		};
		const RGBufferHandle hwHandle{ importReadback(u8"HwVisReadback", hwReadback) };
		const RGBufferHandle hyHandle{ importReadback(u8"HybridVisReadback", hyReadback) };
		struct CmpCopyPassData { RGTextureSRV hw{}; RGTextureSRV hy{}; };
		graph.AddComputePass<CmpCopyPassData>(u8"HybridReadbackCopy",
			[&](ComputePassBuilder& builder, CmpCopyPassData& data)
			{
				data.hw = builder.Read(graph.CreateSRV(hwVis.visBuffer), rhi::PipelineAccess::CopySrc);
				data.hy = builder.Read(graph.CreateSRV(hybridVis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(hwHandle, rhi::PipelineAccess::CopyDst);
				(void)builder.Write(hyHandle, rhi::PipelineAccess::CopyDst);
			},
			[hwReadback, hyReadback, hwTex = hwVis.visBuffer, hyTex = hybridVis.visBuffer](
				const RenderGraphRegistry& registry, const CmpCopyPassData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(hwReadback, 0, registry.GetTexture(hwTex), 0, 0);
				ctx.CopyTextureToBuffer(hyReadback, 0, registry.GetTexture(hyTex), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* hw{ static_cast<const uint32_t*>(_device->GetMappedAddress(hwReadback)) };
		const auto* hy{ static_cast<const uint32_t*>(_device->GetMappedAddress(hyReadback)) };
		uint32_t hwCovered{ 0 };
		uint32_t hyCovered{ 0 };
		uint32_t bothCovered{ 0 };
		uint32_t slotMismatch{ 0 };
		for (uint32_t i{ 0 }; i < 64 * 64; ++i)
		{
			const bool h{ hw[i] != 0 };
			const bool y{ hy[i] != 0 };
			hwCovered += h ? 1u : 0u;
			hyCovered += y ? 1u : 0u;
			if (h && y)
			{
				++bothCovered;
				if (((hw[i] - 1) >> 7) != ((hy[i] - 1) >> 7)) { ++slotMismatch; }
			}
		}
		ASSERT_GT(hwCovered, 0u) << "HW 基準が 1 画素も描いていない(テスト前提が崩れている)";
		ASSERT_GT(hyCovered, 0u) << "ハイブリッドが 1 画素も描いていない(SW マージ経路が機能していない)";
		// 共被覆画素で slot(メッシュレット identity)は完全一致 = マージが凍結契約の payload を保つ。
		EXPECT_EQ(slotMismatch, 0u) << "ハイブリッドと HW で共被覆画素の slot が食い違う";
		// カバレッジは境界 1px 差を許して ±5% 以内(SW/HW の fill 規則差のみ)。
		const uint32_t maxCovered{ (std::max)(hwCovered, hyCovered) };
		EXPECT_LE((maxCovered - (std::min)(hwCovered, hyCovered)) * 20u, maxCovered)
			<< "ハイブリッド/HW のカバレッジ差が 5% 超(hw=" << hwCovered << " hybrid=" << hyCovered << ")";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(hyReadback);
		_device->DestroyBuffer(hwReadback);
	}

	/**
	* **SW ラスタの near 平面クリップ**。near 平面をまたぐ三角形は HW なら HW クリップで正しく描かれるが、
	* SW は自前でクリップしないと**丸ごと落ちて穴になる**(実機で「近い面が消える」の正体)。ここでは
	* クアッドを X 軸まわりに大きく傾け、near 平面手前(カメラ寄り)から可視域へ**またぐ**ように置く。
	* HW と SW のカバレッジが近い(= SW もまたぎ三角形を切って描く)ことを主張。**修正前は SW≈0**。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterClipsTrianglesCrossingNearPlane)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferNearClipQuad");
		_uploads->Flush();

		// SwRasterMatchesHwRaster と同じ既知の front-facing カメラ。**回転は向きを保つ**のでクアッドを
		// X 軸で傾けても前面のまま = 巻き方向の再調整不要。傾け + near 近傍へ寄せて near をまたがせる。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		// near 平面はカメラ(world z=-2, +Z を向く)前方 0.1 = world z≈-1.9。クアッド中心をそこへ寄せ、
		// X 軸 70°傾け + スケール 2 で y 方向の広がりを深さへ倒し、near をまたぐ深さ範囲を作る。
		const Matrix44f model{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 2.0f, 2.0f, 2.0f }, Quaternion::FromRotationX(1.22f), Vector3f{ 0.0f, 0.0f, -1.9f }) };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, model) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		// カリングは通す(near またぎでも境界球は視錐台内)。フラスタムは通常どおり。
		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * 64.0f * m[5];
		view.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		const VisBufferOutput hwVis{ hwRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		const VisBufferOutput swVis{ swRaster.AddPass(graph, 64, 64, scene, outputs, viewProj) };

		const rhi::BufferHandle hwReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HwVisReadback" }) };
		const rhi::BufferHandle swReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwVisReadback" }) };
		const auto importReadback = [&](const char8_t* name, rhi::BufferHandle buffer)
		{
			return graph.ImportBuffer(name, buffer,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
		};
		const RGBufferHandle hwHandle{ importReadback(u8"HwVisReadback", hwReadback) };
		const RGBufferHandle swHandle{ importReadback(u8"SwVisReadback", swReadback) };
		struct CmpCopyPassData { RGTextureSRV hw{}; RGTextureSRV sw{}; };
		graph.AddComputePass<CmpCopyPassData>(u8"NearClipReadbackCopy",
			[&](ComputePassBuilder& builder, CmpCopyPassData& data)
			{
				data.hw = builder.Read(graph.CreateSRV(hwVis.visBuffer), rhi::PipelineAccess::CopySrc);
				data.sw = builder.Read(graph.CreateSRV(swVis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(hwHandle, rhi::PipelineAccess::CopyDst);
				(void)builder.Write(swHandle, rhi::PipelineAccess::CopyDst);
			},
			[hwReadback, swReadback, hwTex = hwVis.visBuffer, swTex = swVis.visBuffer](
				const RenderGraphRegistry& registry, const CmpCopyPassData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(hwReadback, 0, registry.GetTexture(hwTex), 0, 0);
				ctx.CopyTextureToBuffer(swReadback, 0, registry.GetTexture(swTex), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* hw{ static_cast<const uint32_t*>(_device->GetMappedAddress(hwReadback)) };
		const auto* sw{ static_cast<const uint32_t*>(_device->GetMappedAddress(swReadback)) };
		uint32_t hwCovered{ 0 };
		uint32_t swCovered{ 0 };
		for (uint32_t i{ 0 }; i < 64 * 64; ++i)
		{
			hwCovered += (hw[i] != 0) ? 1u : 0u;
			swCovered += (sw[i] != 0) ? 1u : 0u;
		}
		// near またぎのクアッドは画面のかなりの面積を覆う(前提が崩れていないことの確認)。
		ASSERT_GT(hwCovered, 200u) << "HW 基準の被覆が小さすぎ(near またぎ配置になっていない)";
		// **本題**: SW は near またぎ三角形を落とさず切って描くので、HW 被覆の過半を必ず埋める。
		// 修正前(またぎ三角形を丸ごとスキップ)は swCovered≈0 でここで確定的に失敗した。
		EXPECT_GE(swCovered * 2u, hwCovered)
			<< "SW が near またぎ三角形を落として穴になっている(hw=" << hwCovered << " sw=" << swCovered << ")";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(swReadback);
		_device->DestroyBuffer(hwReadback);
	}

	/**
	* **Hi-Z オクルージョンカリング**(Phase A の核心)。手前のオクルーダの後ろのインスタンスが可視集合から
	* 消えることを実 GPU で主張する。1 グラフ完結: cull1(occlusion off)→ VisBuffer ラスタで深度 →
	* HzbPass で Hi-Z 生成 → cull2(occlusion on・同じ Hi-Z を引く)。手動テクスチャ用意は不要。
	*
	* 符号の罠(reverse-Z + Min reduction)の回帰網。occlusion off の cull1 は 2 インスタンス可視、
	* occlusion on の cull2 は手前 1 個だけ = 後ろが Hi-Z で隠れて消える。
	*/
	TEST_F(MeshletVisBufferTest, HzbOcclusionCullsHiddenInstance)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferOcclusionQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		// 実カメラ(0,0,-2)が +Z を向く。手前は **画面全体を覆う大きなオクルーダ**(z=0.5・20倍)、
		// 奥は小さいクアッド(z=4.5・中心)。奥の AABB が触る全テクセルが手前で被覆される = 完全に隠れる。
		// (オクルーダを画面全域にしないと、奥の AABB が未被覆テクセル(深度0=最遠)を拾って保守的に可視になる。)
		// この単体クアッドは画面の ~13% を覆い occlusion の「粗い mip 保守化」に掛かるため、テストは
		// occlusionMinHzbTexels を小さくして保守化を無効化する(実シーンは 1 オブジェクト = 多数の小 meshlet)。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) }; // z=0.5・画面全体
		const Matrix44f behindTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f }) }; // z=4.5・中心

		MeshFeature meshes{ *_device };
		const MeshHandle front{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
		const MeshHandle back{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, behindTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 2u);

		const auto makeCullView = [&](bool occlusion, RGTextureHandle hzb, uint16_t hzbLevels)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = 0.0f; // 常に LOD0(決定性)
			if (occlusion)
			{
				v.prevViewProj = viewProj; // 静止 = 前フレーム行列 = 今フレーム
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(64);
				v.hzbHeight = HzbPass::HalfDimension(64);
				v.hzbMipCount = hzbLevels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 4; // 粗い mip 保守化を実質無効化(小さい合成シーンで隠蔽を検証するため)
			}
			return v;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		// cull1(occlusion off)→ ラスタで深度 → Hi-Z 生成 → cull2(occlusion on・その Hi-Z を引く)。
		const MeshletCullOutputs out1{ cull.AddPasses(graph, scene, makeCullView(false, RGTextureHandle{}, 0)) };
		const VisBufferOutput vis1{ visBuffer.AddPass(graph, 64, 64, scene, out1, viewProj) };
		const HzbResult hzb{ hzbPass.AddPass(graph, vis1.depth, 64, 64) };
		const MeshletCullOutputs out2{ cull.AddPasses(graph, scene, makeCullView(true, hzb.texture, hzb.mipLevels)) };

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 32,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OcclusionReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OcclusionReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = 32, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct OcclusionReadbackData
		{
			RGBufferReadAccess counters1{};
			RGBufferReadAccess counters2{};
		};
		graph.AddComputePass<OcclusionReadbackData>(u8"OcclusionReadbackCopy",
			[&](ComputePassBuilder& builder, OcclusionReadbackData& data)
			{
				data.counters1 = builder.Read(out1.counters, rhi::PipelineAccess::CopySrc);
				data.counters2 = builder.Read(out2.counters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const OcclusionReadbackData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters1), 0, 16);
				ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.counters2), 0, 16);
			});

		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		uint32_t counters[8]{};
		std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
		// counters[0/1] = cull1(occlusion off): 可視インスタンス数 / 合計スロット数。
		EXPECT_EQ(counters[0], 2u) << "occlusion off: 手前も奥も可視";
		EXPECT_EQ(counters[1], 2u) << "occlusion off: 2 メッシュレット";
		// counters[4/5] = cull2(occlusion on): 奥が Hi-Z で隠れて消える。
		EXPECT_EQ(counters[4], 1u) << "occlusion on: 手前 1 個だけ可視(奥は隠れて消える)";
		EXPECT_EQ(counters[5], 1u) << "occlusion on: 1 メッシュレット";

		meshes.ReleaseMesh(back);
		meshes.ReleaseMesh(front);
		_device->DestroyBuffer(readback);
	}

	/**
	* 植生の風の膨張は遮蔽判定(インスタンス単位・メッシュレット単位の相1)にも入る。画面全体の遮蔽物を、風ありの球の
	* 最も手前の点が「膨張なしでは遮蔽物の奥・膨張ありでは手前」になる深さに置く = 膨張を足し忘れた判定だけが落とす。
	* counters[0] = 可視インスタンス数(インスタンス判定)/ 可視リストの埋まったスロット数(メッシュレット判定。スロットは
	* インスタンス段で予約され、メッシュレット段で落ちたものは空きマーカー 0xFFFFFFFF のまま)を別々に見る。
	*/
	TEST_F(MeshletVisBufferGbvTest, FoliageWindSlackAppliesToOcclusion)
	{
		RenderMeshData occluderData{ MakeQuadMesh() };
		BuildMeshlets(occluderData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, occluderData, u8"WindOcclusionOccluder");
		RenderMeshData windData{ MakeQuadMesh() };
		windData.foliageVertices.resize(windData.vertices.size()); // 植生ストリームあり = 風ありインスタンス
		BuildMeshlets(windData);
		ASSERT_EQ(windData.meshlets.size(), 1u);
		StaticMeshRenderResource windResource{ StaticMeshRenderResource::Create(*_device, *_uploads, windData, u8"WindOcclusionFoliage") };
		_uploads->Flush();

		// 風ありの球: インスタンス = AABB の半対角(+ 量子化ずれ)、メッシュレット = cook の球。膨張 = 風の最大変位(FoliageWindBoundsSlack)。
		// 強さ 1.2・ガスト 0.5 → 振幅 1.8 → インスタンス半径の 8.3%。
		FoliageWindParams windParams{};
		windParams.strength = 1.2f;
		windParams.gust = 0.5f;
		const Vector3f extent{ (windResource.BoundsMax() - windResource.BoundsMin()) * 0.5f };
		const float instanceRadius{ extent.Length() + windResource.BoundsQuantizationSlack() };
		const float meshletRadius{ windData.meshlets[0].radius };
		const float slack{ ExpectedFoliageWindSlack(instanceRadius, windParams.strength, windParams.gust, 0.0f) };
		// 遮蔽物の深さ(球の中心からの手前方向の距離)= 両方の球について「膨張なしの手前端 < 遮蔽物 < 膨張ありの手前端」。
		const float lo{ (std::max)(instanceRadius, meshletRadius) };
		const float hi{ (std::min)(instanceRadius, meshletRadius) + slack };
		ASSERT_LT(lo + 0.01f, hi - 0.01f) << "前提: 2 つの球の膨張の窓が重なる";
		const float occluderOffset{ 0.5f * (lo + hi) };

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		// 風ありのクアッドは z = 4.5(中心)。遮蔽物(z = 0.5 のクアッド・画面全体)を z = 4.5 − occluderOffset へ。
		const Matrix44f windTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f }) };
		const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f - occluderOffset }) };

		MeshFeature meshes{ *_device };
		const MeshHandle occluder{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
		const MeshHandle foliage{ meshes.AcquireMesh(windResource, { MakeDefaultBinding() }, windTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		scene.SetFoliageWind(windParams);
		ASSERT_EQ(scene.InstanceCount(), 2u);

		const auto makeCullView = [&](bool occlusion, RGTextureHandle hzb, uint16_t hzbLevels)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = 0.0f;
			if (occlusion)
			{
				v.prevViewProj = viewProj;
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(64);
				v.hzbHeight = HzbPass::HalfDimension(64);
				v.hzbMipCount = hzbLevels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 4;
			}
			return v;
		};
		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs out1{ cull.AddPasses(graph, scene, makeCullView(false, RGTextureHandle{}, 0)) };
		const VisBufferOutput vis1{ visBuffer.AddPass(graph, 64, 64, scene, out1, viewProj) };
		const HzbResult hzb{ hzbPass.AddPass(graph, vis1.depth, 64, 64) };
		const MeshletCullOutputs out2{ cull.AddPasses(graph, scene, makeCullView(true, hzb.texture, hzb.mipLevels)) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 48,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"WindOcclusionReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"WindOcclusionReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = 48, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct ReadbackData { RGBufferReadAccess counters1{}; RGBufferReadAccess counters2{}; RGBufferReadAccess visibleList2{}; };
		graph.AddComputePass<ReadbackData>(u8"WindOcclusionCopy",
			[&](ComputePassBuilder& builder, ReadbackData& data)
			{
				data.counters1 = builder.Read(out1.counters, rhi::PipelineAccess::CopySrc);
				data.counters2 = builder.Read(out2.counters, rhi::PipelineAccess::CopySrc);
				data.visibleList2 = builder.Read(out2.visibleList, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters1), 0, 16);
				ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.counters2), 0, 16);
				ctx.CopyBuffer(readback, 32, registry.GetBuffer(data.visibleList2), 0, 16); // 2 スロット × {instance, meshlet}
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());
		uint32_t counters[12]{};
		std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
		// 密リストは [0, 生存数) だけが有効(全域クリアはしない)。生存数 = counters[8](2 個目のカリングの counters の 3 語目)。
		const uint32_t liveClusters{ (std::min)(counters[6], 2u) };
		uint32_t filledSlots{ 0 };
		for (uint32_t slot = 0; slot < liveClusters; ++slot)
		{
			filledSlots += counters[8 + slot * 2 + 1] != 0xFFFFFFFFu ? 1u : 0u; // visibleList.meshletIndex(空き = 0xFFFFFFFF)
		}
		std::printf("[windocclusion] 半径 instance %.3f / meshlet %.3f / 膨張 %.3f / 遮蔽物 %.3f 手前 → 可視 %u / 埋まったスロット %u\n",
			instanceRadius, meshletRadius, slack, occluderOffset, counters[4], filledSlots);
		EXPECT_EQ(counters[0], 2u) << "前提: 遮蔽なしでは両方可視";
		EXPECT_EQ(counters[4], 2u) << "インスタンス単位の遮蔽判定が風の膨張を足していない";
		EXPECT_EQ(filledSlots, 2u) << "メッシュレット単位(相1)の遮蔽判定が風の膨張を足していない";

		meshes.ReleaseMesh(foliage);
		meshes.ReleaseMesh(occluder);
		_device->DestroyBuffer(readback);
		_device->WaitIdle();
		windResource.Destroy(*_device);
	}

	/**
	* 密リストは全域クリアしない(Docs/Design/MeshletRevision.md B1-a)。読み手(HW / SW ラスタ・影・velocity)は 2D タイル化で
	* 4,096 グループの倍数ぶん起動され、「起動範囲のうち生存数を超える位置は空きマーカー」を前提にしている。
	* 同じリソースプールで 1 回目に 8,192 個より多いクラスタを生存させて密リストを空きでない値で埋め、2 回目に生存数を
	* 4,096〜8,192 の間へ減らす。2 回目の密リストは [0, 生存数) が空きでなく、[生存数, 8,192) がすべて空きマーカーでなければならない
	* (詰めの走査が起動端数を埋めていないと、1 回目の値が残って余計なクラスタが描かれる)。
	*/
	TEST_F(MeshletVisBufferTest, CompactedListPadsDispatchRemainderWithoutFullClear)
	{
		RenderMeshData meshData{ MakeBumpyGrid(48) };
		BuildMeshlets(meshData);
		const uint32_t lod0Clusters{ meshData.meshletLods[0].meshletCount };
		ASSERT_GT(lod0Clusters, 0u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"PadRemainderGrid");
		_uploads->Flush();

		constexpr uint32_t kTile{ 4096 }; // MeshletGpuScene.slang の kDispatchTileWidth
		// 1 回目は 2 タイルを超える数、2 回目は 1 タイルと 2 タイルの間(端数が出る数)。
		const uint32_t instancesA{ (2 * kTile + 600) / lod0Clusters + 1 };
		const uint32_t instancesB{ (kTile + 700) / lod0Clusters + 1 };
		ASSERT_LT(instancesB * lod0Clusters, 2 * kTile - 64) << "前提: 2 回目の生存数が 2 タイルに届かない";
		constexpr float kSpacing{ 6.0f }; // グリッドの幅 4.8 より広い = 隣と重ならない

		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < instancesA; ++i)
		{
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::Identity, Vector3f{ static_cast<float>(i) * kSpacing, 0.0f, 0.0f }) };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, transform));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), instancesA);
		ASSERT_GE(scene.VisibleMeshletCapacity(), 2 * kTile);

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		constexpr uint64_t kListBytes{ uint64_t{ 2 } * kTile * 8 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kListBytes + 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"PadRemainderReadback" }) };

		// keepInstances 個目までを視錐台に入れてカリングし、生存数と密リストの先頭 2 タイルぶんを読み戻す。
		const auto run = [&](const uint32_t keepInstances, std::vector<uint32_t>& outList) -> uint32_t
		{
			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0e9f; // 全受理
			}
			// 平面 x <= (keepInstances - 0.5) × 間隔。それより先のインスタンスは外。
			view.frustumPlanes[0][0] = -1.0f;
			view.frustumPlanes[0][3] = (static_cast<float>(keepInstances) - 0.5f) * kSpacing;
			view.cameraPos = Vector3f{ 0.0f, 0.0f, -50.0f }; // 面(法線 -Z)の表側
			view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			view.lodScale = 32.0f;
			view.lodPixelThreshold = 0.0f; // 常に LOD0

			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PadRemainderReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kListBytes + 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; };
			graph.AddComputePass<CopyData>(u8"PadRemainderCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.list = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, kListBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, kListBytes);
					ctx.CopyBuffer(readback, kListBytes, registry.GetBuffer(data.counters), 0, 16);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			outList.assign(words, words + 2 * kTile * 2);
			return words[2 * kTile * 2 + 2]; // counters[8] = 生存クラスタ数
		};

		std::vector<uint32_t> listA{};
		const uint32_t liveA{ run(instancesA, listA) };
		ASSERT_GE(liveA, 2 * kTile) << "前提: 1 回目は先頭 2 タイルを空きでない値で埋める";
		for (uint32_t slot = 0; slot < 2 * kTile; ++slot)
		{
			ASSERT_NE(listA[slot * 2 + 1], 0xFFFFFFFFu) << "1 回目 slot " << slot;
		}

		std::vector<uint32_t> listB{};
		const uint32_t liveB{ run(instancesB, listB) };
		ASSERT_GT(liveB, kTile) << "前提: 2 回目は 1 タイルを超える(起動グループ数が 2 タイルへ切り上がる)";
		ASSERT_LT(liveB, 2 * kTile) << "前提: 2 回目は 2 タイルに届かない(端数がある)";
		uint32_t emptyInLive{ 0 };
		uint32_t staleInRemainder{ 0 };
		for (uint32_t slot = 0; slot < 2 * kTile; ++slot)
		{
			const bool empty{ listB[slot * 2 + 1] == 0xFFFFFFFFu };
			if (slot < liveB)
			{
				emptyInLive += empty ? 1u : 0u;
			}
			else
			{
				staleInRemainder += empty ? 0u : 1u;
			}
		}
		std::printf("[padremainder] lod0=%u 1 回目 生存 %u / 2 回目 生存 %u 端数 %u\n", lod0Clusters, liveA, liveB, 2 * kTile - liveB);
		EXPECT_EQ(emptyInLive, 0u) << "密リストの [0, 生存数) に空きが混ざっている";
		EXPECT_EQ(staleInRemainder, 0u) << "起動端数 [生存数, 8192) に前の値が残っている(余計なクラスタが描かれる)";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
	}

	/**
	* 一括カリング(AddMultiViewPasses。影のカスケード)でも、密リストの起動端数は空きマーカーで埋まる
	* (CompactedListPadsDispatchRemainderWithoutFullClear の Multi 版。ビューごとのバッファは単相とは別物なので、
	* 同じプールで 1 回目に全ビューを 2 タイル超で埋めてから、2 回目に端数の出る生存数へ減らす)。
	*/
	TEST_F(MeshletVisBufferTest, MultiViewCompactedListPadsDispatchRemainder)
	{
		RenderMeshData meshData{ MakeBumpyGrid(48) };
		BuildMeshlets(meshData);
		const uint32_t lod0Clusters{ meshData.meshletLods[0].meshletCount };
		ASSERT_GT(lod0Clusters, 0u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MultiPadRemainderGrid");
		_uploads->Flush();

		constexpr uint32_t kTile{ 4096 };
		const uint32_t instancesA{ (2 * kTile + 600) / lod0Clusters + 1 };
		const uint32_t instancesB[2]{ (kTile + 700) / lod0Clusters + 1, (kTile + 1900) / lod0Clusters + 1 };
		constexpr float kSpacing{ 6.0f };

		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < instancesA; ++i)
		{
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::Identity, Vector3f{ static_cast<float>(i) * kSpacing, 0.0f, 0.0f }) };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, transform));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GE(scene.VisibleMeshletCapacity(), 2 * kTile);

		const auto makeView = [&](const uint32_t keepInstances)
		{
			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0e9f; // 全受理
			}
			view.frustumPlanes[0][0] = -1.0f; // 平面 x <= (keepInstances - 0.5) × 間隔
			view.frustumPlanes[0][3] = (static_cast<float>(keepInstances) - 0.5f) * kSpacing;
			view.orthoLod = true;          // 影のビューと同じ設定(距離によらない LOD・コーン無効)
			view.coneCullEnabled = false;
			view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			view.lodScale = 32.0f;
			view.lodPixelThreshold = 0.0f; // 常に LOD0
			return view;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		constexpr uint64_t kListBytes{ uint64_t{ 2 } * kTile * 8 };
		constexpr uint64_t kViewBytes{ kListBytes + 16 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kViewBytes * 2,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MultiPadRemainderReadback" }) };

		// 2 ビューを一括でカリングし、ビューごとに [密リストの先頭 2 タイル | counters] を読み戻す。
		const auto run = [&](const uint32_t keep0, const uint32_t keep1, std::vector<uint32_t>& outWords)
		{
			const MeshletCullViewParams views[2]{ makeView(keep0), makeView(keep1) };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullOutputs outputs[2]{};
			cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ views, 2 }, outputs);
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MultiPadRemainderReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kViewBytes * 2, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess lists[2]{}; RGBufferReadAccess counters[2]{}; };
			graph.AddComputePass<CopyData>(u8"MultiPadRemainderCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					for (uint32_t v = 0; v < 2; ++v)
					{
						data.lists[v] = builder.Read(outputs[v].visibleList, rhi::PipelineAccess::CopySrc);
						data.counters[v] = builder.Read(outputs[v].counters, rhi::PipelineAccess::CopySrc);
					}
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, kListBytes, kViewBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					for (uint32_t v = 0; v < 2; ++v)
					{
						ctx.CopyBuffer(readback, kViewBytes * v, registry.GetBuffer(data.lists[v]), 0, kListBytes);
						ctx.CopyBuffer(readback, kViewBytes * v + kListBytes, registry.GetBuffer(data.counters[v]), 0, 16);
					}
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			outWords.assign(words, words + kViewBytes * 2 / 4);
		};
		constexpr uint32_t kViewWords{ static_cast<uint32_t>(kViewBytes / 4) };
		constexpr uint32_t kLiveWord{ 2 * kTile * 2 + 2 }; // counters[8] = 生存クラスタ数

		std::vector<uint32_t> first{};
		run(instancesA, instancesA, first);
		for (uint32_t v = 0; v < 2; ++v)
		{
			ASSERT_GE(first[kViewWords * v + kLiveWord], 2 * kTile) << "前提: 1 回目はビュー " << v << " の先頭 2 タイルを埋める";
		}

		std::vector<uint32_t> second{};
		run(instancesB[0], instancesB[1], second);
		for (uint32_t v = 0; v < 2; ++v)
		{
			const uint32_t* const list{ second.data() + kViewWords * v };
			const uint32_t live{ list[kLiveWord] };
			ASSERT_GT(live, kTile) << "前提: ビュー " << v << " は 1 タイルを超える";
			ASSERT_LT(live, 2 * kTile) << "前提: ビュー " << v << " は 2 タイルに届かない";
			uint32_t emptyInLive{ 0 };
			uint32_t staleInRemainder{ 0 };
			for (uint32_t slot = 0; slot < 2 * kTile; ++slot)
			{
				const bool empty{ list[slot * 2 + 1] == 0xFFFFFFFFu };
				(slot < live ? emptyInLive : staleInRemainder) += (slot < live) == empty ? 1u : 0u;
			}
			EXPECT_EQ(emptyInLive, 0u) << "ビュー " << v << ": 密リストの [0, 生存数) に空きが混ざっている";
			EXPECT_EQ(staleInRemainder, 0u) << "ビュー " << v << ": 起動端数に前の値が残っている";
		}
		EXPECT_NE(second[kLiveWord], second[kViewWords + kLiveWord]) << "前提: 2 ビューの生存数が違う(ビューごとに端数を埋めている)";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
	}

	/**
	* 二相の相2(追記詰め)でも、密リストの起動端数は空きマーカーで埋まる(MeshletRevision.md B1-a)。相2 のラスタは
	* 復活数 n2 ぶんのグループを、密リストの位置 n1(相1 の生存数)から起動する。n2 が 4,096 を超えると起動数は
	* 4,096 の倍数へ切り上がるので、[n1 + n2, n1 + 切り上げ位置) が空きマーカーでなければならない。
	*
	* 奥行き方向に並べた板(起伏つきグリッド)を、画面の左半分だけ隠す遮蔽物(前フレーム Hi-Z)で判定する:
	* 相1 = 右半分のクラスタが生存(n1)・左半分は退避 → 相1 の深度から作った今フレーム Hi-Z には左半分が無い → 相2 で左半分が復活(n2)。
	* 同じプールで先に全クラスタ(遮蔽なし)を生存させ、密リストを空きでない値で埋めておく。
	* 読み手まで通す: 相2 の追記ラスタ後の深度が、遮蔽なしで描いた深度とバイト一致する(復活分が欠けず、端数の位置から余計な
	* クラスタも描かれていない。深度を読み戻すので追記ラスタのパスがグラフから除去されない)。
	*/
	TEST_F(MeshletVisBufferTest, TwoPhaseAppendPadsDispatchRemainder)
	{
		RenderMeshData meshData{ MakeBumpyGrid(48) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"AppendPadGrid");
		RenderMeshData occluderData{ MakeQuadMesh() };
		BuildMeshlets(occluderData);
		StaticMeshRenderResource occluderResource{ StaticMeshRenderResource::Create(*_device, *_uploads, occluderData, u8"AppendPadOccluder") };
		_uploads->Flush();

		constexpr uint32_t kTile{ 4096 };
		constexpr uint32_t kSize{ 256 };
		constexpr uint32_t kInstances{ 720 };  // 1 回目(全部)= 密リストを埋める数
		constexpr uint32_t kTwoPhaseInstances{ 400 }; // 2 回目(二相)で視錐台に入れる数
		constexpr float kDepthStep{ 0.02f };

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		// 板: 0.2 倍(幅 0.96)を奥行き方向へ並べる。どれも画面の中央に収まる。
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < kInstances; ++i)
		{
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.2f, 0.2f, 0.2f },
				Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 1.0f + static_cast<float>(i) * kDepthStep }) };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, transform));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GE(capacity, 6 * kTile);

		// 遮蔽物: 画面の左半分(ワールド +X はこのカメラで画面のどちらか片側。x >= 0 を覆う)を手前で塞ぐ。
		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(occluderResource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 20.0f, 40.0f, 1.0f }, Quaternion::Identity, Vector3f{ 10.0f, 0.0f, 0.0f })) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);

		// 視錐台は全受理 + 奥行きの上限(keepInstances 個目まで)。遮蔽は別に prevViewProj と Hi-Z で判定する。
		const auto makeView = [&](const uint32_t keepInstances, RGTextureHandle hzb, uint16_t levels)
		{
			MeshletCullViewParams v{};
			for (float(&plane)[4] : v.frustumPlanes)
			{
				plane[3] = 1.0e9f;
			}
			v.frustumPlanes[0][2] = -1.0f; // 平面 z <= 上限
			v.frustumPlanes[0][3] = 1.0f + (static_cast<float>(keepInstances) - 0.5f) * kDepthStep + 0.1f;
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
			v.lodPixelThreshold = 0.0f; // 常に LOD0
			v.prevViewProj = viewProj;  // 静止
			if (hzb.IsValid())
			{
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(kSize);
				v.hzbHeight = HzbPass::HalfDimension(kSize);
				v.hzbMipCount = levels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 4;
			}
			return v;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass raster{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
		constexpr uint32_t kReadSlots{ 6 * kTile };
		constexpr uint64_t kListBytes{ uint64_t{ kReadSlots } * 8 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kListBytes + 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"AppendPadReadback" }) };
		const auto addReadback = [&](RenderGraph& graph, const MeshletCullOutputs& outputs)
		{
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"AppendPadReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kListBytes + 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; };
			graph.AddComputePass<CopyData>(u8"AppendPadCopy",
				[&, readbackHandle](ComputePassBuilder& builder, CopyData& data)
				{
					data.list = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, kListBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, kListBytes);
					ctx.CopyBuffer(readback, kListBytes, registry.GetBuffer(data.counters), 0, 16);
				});
		};

		// ---- 1 回目: 遮蔽なし・全部 → 密リストの先頭 6 タイルを空きでない値で埋める。 ----
		{
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs all{ cull.AddPasses(graph, scene, makeView(kInstances, RGTextureHandle{}, 0)) };
			addReadback(graph, all);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			ASSERT_GE(words[kReadSlots * 2 + 2], kReadSlots) << "前提: 1 回目は読み戻す範囲(先頭 6 タイル)を埋める";
		}

		// ---- 2 回目: 二相。遮蔽物の Hi-Z → 相1 → 相1 の深度の Hi-Z → 相2(復活 + 追記詰め)→ 追記ラスタ。 ----
		RenderGraph graph{ *_device, *_pool };
		// リファレンス: 同じ範囲を遮蔽なしで描いた深度。
		const MeshletCullOutputs refCull{ cull.AddPasses(graph, scene, makeView(kTwoPhaseInstances, RGTextureHandle{}, 0)) };
		const VisBufferOutput refVis{ raster.AddPass(graph, kSize, kSize, scene, refCull, viewProj) };
		const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, makeView(kInstances, RGTextureHandle{}, 0)) };
		const VisBufferOutput occVis{ raster.AddPass(graph, kSize, kSize, occScene, occCull, viewProj) };
		const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, kSize, kSize) };
		MeshletCullViewParams phase1View{ makeView(kTwoPhaseInstances, prevHzb.texture, prevHzb.mipLevels) };
		phase1View.twoPhaseDeferred = true;
		const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
		const VisBufferOutput vis1{ raster.AddPass(graph, kSize, kSize, scene, cull1, viewProj) };
		const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, kSize, kSize) };
		const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1,
			makeView(kTwoPhaseInstances, hzb1.texture, hzb1.mipLevels)) };
		ASSERT_TRUE(deferredOut.meshDispatchArgs.IsValid());
		(void)raster.AddAppendPass(graph, scene, cull1.visibleList, deferredOut.meshDispatchArgs, cull1.counters, capacity, vis1, viewProj);
		addReadback(graph, cull1);
		// 深度 2 枚(256x256 D32 = 行 1024B)。追記ラスタの後の vis1.depth を読む = 追記パスが消費される。
		constexpr uint64_t kDepthBytes{ uint64_t{ kSize } * kSize * 4 };
		const rhi::BufferHandle depthReadback{ _device->CreateBuffer({ .sizeInBytes = kDepthBytes * 2,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"AppendPadDepthReadback" }) };
		const RGBufferHandle depthReadbackHandle{ graph.ImportBuffer(u8"AppendPadDepthReadback", depthReadback,
			rhi::BufferDesc{ .sizeInBytes = kDepthBytes * 2, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct DepthCopyData { RGTextureSRV refDepth{}; RGTextureSRV twoPhaseDepth{}; };
		graph.AddComputePass<DepthCopyData>(u8"AppendPadDepthCopy",
			[&](ComputePassBuilder& builder, DepthCopyData& data)
			{
				data.refDepth = builder.Read(graph.CreateSRV(refVis.depth), rhi::PipelineAccess::CopySrc);
				data.twoPhaseDepth = builder.Read(graph.CreateSRV(vis1.depth), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(depthReadbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[depthReadback, kDepthBytes, refTex = refVis.depth, twoPhaseTex = vis1.depth](
				const RenderGraphRegistry& registry, const DepthCopyData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(depthReadback, 0, registry.GetTexture(refTex), 0, 0);
				ctx.CopyTextureToBuffer(depthReadback, kDepthBytes, registry.GetTexture(twoPhaseTex), 0, 0);
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());

		{
			const auto* depthBytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(depthReadback)) };
			const auto* refDepth{ reinterpret_cast<const float*>(depthBytes) };
			uint32_t covered{ 0 };
			for (uint32_t i = 0; i < kSize * kSize; ++i)
			{
				covered += refDepth[i] != 0.0f ? 1u : 0u;
			}
			EXPECT_GT(covered, 1000u) << "前提: リファレンス深度に幾何がある";
			EXPECT_EQ(0, std::memcmp(depthBytes, depthBytes + kDepthBytes, kDepthBytes))
				<< "二相(追記ラスタ後)の深度が遮蔽なしと不一致(復活分の欠け、または端数の位置から余計なクラスタを描いた)";
		}

		const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
		const uint32_t n1{ words[kReadSlots * 2 + 2] }; // counters[8] = 相1 の生存数
		const uint32_t n2{ words[kReadSlots * 2 + 3] }; // counters[12] = 相2 の復活数
		const uint32_t launched{ (n2 + kTile - 1) / kTile * kTile };
		std::printf("[appendpad] 相1 生存 %u / 相2 復活 %u → 追記範囲 [%u, %u) 起動端数 [%u, %u)\n", n1, n2, n1, n1 + n2, n1 + n2, n1 + launched);
		ASSERT_GT(n1, 0u) << "前提: 相1 で生存するクラスタがある(追記の位置が 0 でない)";
		ASSERT_GT(n2, kTile) << "前提: 復活数が 1 タイルを超える(起動数が切り上がる)";
		ASSERT_NE(n2 % kTile, 0u) << "前提: 復活数に端数がある";
		ASSERT_LE(n1 + launched, kReadSlots) << "前提: 読み戻した範囲に起動端数が収まる";
		uint32_t emptyInPhase1{ 0 };
		uint32_t emptyInAppended{ 0 };
		uint32_t staleInRemainder{ 0 };
		for (uint32_t slot = 0; slot < n1 + launched; ++slot)
		{
			const bool empty{ words[slot * 2 + 1] == 0xFFFFFFFFu };
			if (slot < n1) { emptyInPhase1 += empty ? 1u : 0u; }
			else if (slot < n1 + n2) { emptyInAppended += empty ? 1u : 0u; }
			else { staleInRemainder += empty ? 0u : 1u; }
		}
		EXPECT_EQ(emptyInPhase1, 0u) << "相1 の範囲 [0, n1) が消されている";
		EXPECT_EQ(emptyInAppended, 0u) << "追記範囲 [n1, n1 + n2) に空きが混ざっている";
		EXPECT_EQ(staleInRemainder, 0u) << "相2 の起動端数に前の値が残っている(余計なクラスタが描かれる)";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		occMeshes.ReleaseMesh(occ);
		_device->DestroyBuffer(readback);
		_device->DestroyBuffer(depthReadback);
		_device->WaitIdle();
		occluderResource.Destroy(*_device);
	}

	/**
	* hybrid(SW / HW)のカリングは密リストを **[HW 担当][SW 担当] の 2 区画**に詰め、区画ごとの起動引数を出す
	* (Docs/Design/MeshletRevision.md B4-a。担当でない側が全数を起動して読み飛ばす無駄を無くす)。
	* 手前の板の束(投影が大きい = HW 担当)と、横にずらした奥の板の束(投影が小さい = SW 担当)を置き、どちらも 4,096 個を超える
	* クラスタを生存させる。同じプールで先に全数を単相・分類なしで生存させ、密リストを空きでない値で埋めておく。
	*  - リスト: [0, H) が全部 HW 担当・[H, n1) が全部 SW 担当・各区画の中は予約スロット順(インスタンス → クラスタの昇順)。
	*  - counters[16] = H、起動引数 3 つ(全数 / HW / SW)、起動端数 [n1, max(切り上げ(n1), H + 切り上げ(W))) が空きマーカー。
	*  - 読み手: hybrid のラスタ(HW は H グループ・SW は W グループを位置 H から)の絵が、同じカリング結果を全部 HW で描いた絵と
	*    共被覆の画素で同じクラスタを指し、SW 担当のクラスタ(slot >= H)の画素が実際に描かれている(SW ラスタの開始位置が合っている)。
	*/
	TEST_F(MeshletVisBufferTest, HybridPartitionsCompactedListByRasterClass)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData meshData{ MakeBumpyGrid(48) };
		BuildMeshlets(meshData);
		const uint32_t lod0PerInstance{ meshData.meshletLods[0].meshletCount };
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"HybridPartitionGrid");
		_uploads->Flush();

		constexpr uint32_t kTile{ 4096 };
		constexpr uint32_t kSize{ 256 };
		constexpr uint32_t kPerGroup{ 140 }; // 手前 / 奥 それぞれの板の数
		constexpr float kDepthStep{ 0.01f };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		// 手前の束(z = 1〜、画面中央)と奥の束(z = 30〜、ワールド x = +8 = 画面の端寄り)を**交互に**登録する
		// (予約スロット順で HW 担当と SW 担当が混ざる = 安定な分割が要る並び)。
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < kPerGroup * 2; ++i)
		{
			const bool nearGroup{ (i % 2) == 0 };
			const float step{ static_cast<float>(i / 2) * kDepthStep };
			// 奥の束は**後に登録した板ほど手前**に置く: 見える板(束の最前面)が SW 区画の末尾に来る。SW ラスタが位置 0 から
			// 起動すると(開始位置の加算漏れ)、切り上げた起動範囲 [0, 8192) は SW 区画の末尾に届かず、見える板が描かれない。
			const float farStep{ static_cast<float>(kPerGroup - 1 - i / 2) * kDepthStep };
			const Vector3f position{ nearGroup ? Vector3f{ 0.0f, 0.0f, 1.0f + step } : Vector3f{ 8.0f, 0.0f, 30.0f + farStep } };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.2f, 0.2f, 0.2f }, Quaternion::Identity, position)));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GE(capacity, 4 * kTile);

		const auto makeView = [&](const float swPixelThreshold)
		{
			MeshletCullViewParams v{};
			for (float(&plane)[4] : v.frustumPlanes)
			{
				plane[3] = 1.0e9f; // 全受理(視錐台の外の板も数に入れる。ラスタはクリップする)
			}
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
			v.lodPixelThreshold = 0.0f; // 常に LOD0
			v.swPixelThreshold = swPixelThreshold;
			return v;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		constexpr uint32_t kReadSlots{ 4 * kTile };
		constexpr uint64_t kListBytes{ uint64_t{ kReadSlots } * 8 };
		constexpr uint64_t kClassBytes{ uint64_t{ kReadSlots } * 4 };
		constexpr uint64_t kTailBytes{ 32 + 16 * 3 }; // counters + 起動引数 3 つ
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kListBytes + kClassBytes + kTailBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HybridPartitionReadback" }) };
		const auto importReadback = [&](RenderGraph& graph)
		{
			return graph.ImportBuffer(u8"HybridPartitionReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kListBytes + kClassBytes + kTailBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
		};

		// ---- 1 回目: 分類なし・全数 → 密リストの先頭 4 タイルを空きでない値で埋める。 ----
		{
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs all{ cull.AddPasses(graph, scene, makeView(0.0f)) };
			EXPECT_FALSE(all.hwDispatchArgs.IsValid()) << "分類なしでは 2 区画の起動引数を出さない";
			const RGBufferHandle readbackHandle{ importReadback(graph) };
			struct CopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; };
			graph.AddComputePass<CopyData>(u8"HybridPartitionPoisonCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.list = builder.Read(all.visibleList, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(all.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, kListBytes, kClassBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, kListBytes);
					ctx.CopyBuffer(readback, kListBytes + kClassBytes, registry.GetBuffer(data.counters), 0, 32);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			const uint32_t* const counters{ words + (kListBytes + kClassBytes) / 4 };
			ASSERT_GE(counters[2], 2 * kTile) << "前提: 1 回目で 2 タイル以上が生存";
			EXPECT_EQ(counters[4], counters[2]) << "分類なしでは HW 担当の数 = 生存数";
		}

		// ---- 2 回目: hybrid。カリング → [全部 HW の基準] と [hybrid = HW + SW マージ] を描く。 ----
		constexpr float kThresholdPx{ 3.0f }; // 手前の束のクラスタ(5px 以上)は HW、奥の束(1px 未満)は SW
		constexpr uint64_t kImageBytes{ uint64_t{ kSize } * kSize * 4 };
		const rhi::BufferHandle imageReadback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes * 2,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HybridPartitionImages" }) };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, makeView(kThresholdPx)) };
		ASSERT_TRUE(outputs.hwDispatchArgs.IsValid());
		ASSERT_TRUE(outputs.swDispatchArgs.IsValid());
		const VisBufferOutput hwVis{ hwRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj) };
		const VisBufferOutput hybridVis{ hwRaster.AddPass(graph, kSize, kSize, scene, outputs, viewProj, true) };
		swRaster.AddMergePass(graph, kSize, kSize, scene, outputs, viewProj, hybridVis);
		const RGBufferHandle readbackHandle{ importReadback(graph) };
		const RGBufferHandle imageHandle{ graph.ImportBuffer(u8"HybridPartitionImages", imageReadback,
			rhi::BufferDesc{ .sizeInBytes = kImageBytes * 2, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGBufferReadAccess list{};
			RGBufferReadAccess slotClass{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess args[3]{};
			RGTextureSRV hw{};
			RGTextureSRV hybrid{};
		};
		graph.AddComputePass<CopyData>(u8"HybridPartitionCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.list = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
				data.slotClass = builder.Read(outputs.slotClass, rhi::PipelineAccess::CopySrc);
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				data.args[0] = builder.Read(outputs.meshDispatchArgs, rhi::PipelineAccess::CopySrc);
				data.args[1] = builder.Read(outputs.hwDispatchArgs, rhi::PipelineAccess::CopySrc);
				data.args[2] = builder.Read(outputs.swDispatchArgs, rhi::PipelineAccess::CopySrc);
				data.hw = builder.Read(graph.CreateSRV(hwVis.visBuffer), rhi::PipelineAccess::CopySrc);
				data.hybrid = builder.Read(graph.CreateSRV(hybridVis.visBuffer), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				(void)builder.Write(imageHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, imageReadback, kListBytes, kClassBytes, kImageBytes, hwTex = hwVis.visBuffer, hybridTex = hybridVis.visBuffer](
				const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, kListBytes);
				ctx.CopyBuffer(readback, kListBytes, registry.GetBuffer(data.slotClass), 0, kClassBytes);
				ctx.CopyBuffer(readback, kListBytes + kClassBytes, registry.GetBuffer(data.counters), 0, 32);
				for (uint32_t i = 0; i < 3; ++i)
				{
					ctx.CopyBuffer(readback, kListBytes + kClassBytes + 32 + 16ull * i, registry.GetBuffer(data.args[i]), 0, 12);
				}
				ctx.CopyTextureToBuffer(imageReadback, 0, registry.GetTexture(hwTex), 0, 0);
				ctx.CopyTextureToBuffer(imageReadback, kImageBytes, registry.GetTexture(hybridTex), 0, 0);
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
		const uint32_t* const list{ words };
		const uint32_t* const slotClass{ words + kListBytes / 4 };
		const uint32_t* const counters{ words + (kListBytes + kClassBytes) / 4 };
		const uint32_t* const args{ counters + 8 };
		const uint32_t live{ counters[2] };
		const uint32_t hwCount{ counters[4] };
		ASSERT_LE(hwCount, live);
		const uint32_t swCount{ live - hwCount };
		const auto roundUp = [](const uint32_t n) { return n <= kTile ? n : (n + kTile - 1) / kTile * kTile; };
		const uint32_t padEnd{ (std::max)(roundUp(live), hwCount + roundUp(swCount)) };
		std::printf("[hybridpartition] 生存 %u = HW 担当 %u + SW 担当 %u / 起動端数 [%u, %u)\n", live, hwCount, swCount, live, padEnd);
		ASSERT_GT(hwCount, kTile) << "前提: HW 担当が 1 タイルを超える";
		ASSERT_GT(swCount, kTile) << "前提: SW 担当が 1 タイルを超える";
		ASSERT_NE(hwCount % kTile, 0u);
		ASSERT_NE(swCount % kTile, 0u);
		ASSERT_LE(padEnd, kReadSlots) << "前提: 読み戻した範囲に起動端数が収まる";
		ASSERT_GT(live - lod0PerInstance, roundUp(swCount))
			<< "前提: SW 区画の末尾の板(= 見える板)が、位置 0 から SW の数だけ起動した範囲の外にある";

		// 起動引数(2D タイル: {min(n, 4096), ceil(n / 4096), 1})。
		const auto expectArgs = [&](const uint32_t* const a, const uint32_t n, const char* const name)
		{
			EXPECT_EQ(a[0], (std::min)(n, kTile)) << name;
			EXPECT_EQ(a[1], (n + kTile - 1) / kTile) << name;
			EXPECT_EQ(a[2], 1u) << name;
		};
		expectArgs(args + 0, live, "全数");
		expectArgs(args + 4, hwCount, "HW 担当");
		expectArgs(args + 8, swCount, "SW 担当");

		// 区画: 分類・空き・予約スロット順(インスタンス → クラスタの昇順)。インスタンスは偶数 = 手前(HW)、奇数 = 奥(SW)。
		uint32_t wrongClass{ 0 };
		uint32_t emptyInLive{ 0 };
		uint32_t outOfOrder{ 0 };
		uint32_t wrongGroup{ 0 };
		uint32_t staleInRemainder{ 0 };
		for (uint32_t slot = 0; slot < padEnd; ++slot)
		{
			const uint32_t instance{ list[slot * 2] };
			const uint32_t meshlet{ list[slot * 2 + 1] };
			if (slot >= live)
			{
				staleInRemainder += meshlet != 0xFFFFFFFFu ? 1u : 0u;
				continue;
			}
			const bool swRegion{ slot >= hwCount };
			emptyInLive += meshlet == 0xFFFFFFFFu ? 1u : 0u;
			wrongClass += (slotClass[slot] != 0) != swRegion ? 1u : 0u;
			wrongGroup += ((instance % 2) != 0) != swRegion ? 1u : 0u;
			const bool regionStart{ slot == 0 || slot == hwCount };
			if (!regionStart)
			{
				const uint32_t prevInstance{ list[(slot - 1) * 2] };
				const uint32_t prevMeshlet{ list[(slot - 1) * 2 + 1] };
				outOfOrder += (prevInstance < instance || (prevInstance == instance && prevMeshlet < meshlet)) ? 0u : 1u;
			}
		}
		EXPECT_EQ(emptyInLive, 0u) << "密リストの [0, 生存数) に空きが混ざっている";
		EXPECT_EQ(wrongClass, 0u) << "区画と分類が合わない([0, H) = HW 担当・[H, n1) = SW 担当)";
		EXPECT_EQ(wrongGroup, 0u) << "手前の束が HW 区画・奥の束が SW 区画に入っていない(分類の前提が崩れている)";
		EXPECT_EQ(outOfOrder, 0u) << "区画の中が予約スロット順でない(安定な分割になっていない)";
		EXPECT_EQ(staleInRemainder, 0u) << "起動端数に前の値が残っている";

		// 読み手: hybrid の絵 = 全部 HW の絵(共被覆の画素で同じクラスタ)。SW 担当(slot >= H)の画素が描かれている。
		const auto* images{ static_cast<const uint32_t*>(_device->GetMappedAddress(imageReadback)) };
		const uint32_t* const hw{ images };
		const uint32_t* const hybrid{ images + kImageBytes / 4 };
		uint32_t hwCovered{ 0 }, hybridCovered{ 0 }, slotMismatch{ 0 };
		uint32_t hwSwPixels{ 0 }, hybridSwPixels{ 0 }, hybridHwPixels{ 0 };
		for (uint32_t i = 0; i < kSize * kSize; ++i)
		{
			const bool h{ hw[i] != 0 };
			const bool y{ hybrid[i] != 0 };
			hwCovered += h ? 1u : 0u;
			hybridCovered += y ? 1u : 0u;
			if (h && ((hw[i] - 1) >> 7) >= hwCount) { ++hwSwPixels; }
			if (y)
			{
				(((hybrid[i] - 1) >> 7) >= hwCount ? hybridSwPixels : hybridHwPixels) += 1u;
			}
			if (h && y && ((hw[i] - 1) >> 7) != ((hybrid[i] - 1) >> 7)) { ++slotMismatch; }
		}
		std::printf("[hybridpartition] 画素: 全 HW %u(うち SW 担当のクラスタ %u)/ hybrid %u(HW 担当 %u + SW 担当 %u)\n",
			hwCovered, hwSwPixels, hybridCovered, hybridHwPixels, hybridSwPixels);
		ASSERT_GT(hwSwPixels, 8u) << "前提: 基準の絵に SW 担当のクラスタが見えている";
		EXPECT_GT(hybridHwPixels, 100u) << "hybrid で HW 担当のクラスタが描かれていない";
		EXPECT_GT(hybridSwPixels * 2u, hwSwPixels) << "hybrid で SW 担当のクラスタが描かれていない(SW ラスタの開始位置・起動数)";
		EXPECT_EQ(slotMismatch, 0u) << "hybrid と全 HW で、共被覆の画素が指すクラスタが食い違う";
		const uint32_t maxCovered{ (std::max)(hwCovered, hybridCovered) };
		EXPECT_LE((maxCovered - (std::min)(hwCovered, hybridCovered)) * 20u, maxCovered)
			<< "hybrid / 全 HW の被覆の差が 5% 超(hw=" << hwCovered << " hybrid=" << hybridCovered << ")";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
		_device->DestroyBuffer(imageReadback);
	}

	namespace
	{
		/**
		* 三角形の数を指定したクラスタで組んだ格子(SW ラスタの wave 詰めのテスト用)。MakeBumpyGrid の三角形を並び順のまま、
		* counts を巡回した数ずつ切り分けて 1 段(LOD0 だけ・DAG なし)のメッシュレットにする。コーンは使わない(ビューで切る)。
		*/
		[[nodiscard]] RenderMeshData MakeSizedClusterGrid(const uint32_t cells, const std::vector<uint32_t>& counts)
		{
			RenderMeshData mesh{ MakeBumpyGrid(cells) };
			const uint32_t triangleCount{ static_cast<uint32_t>(mesh.indices.size() / 3) };
			uint32_t next{ 0 };
			for (size_t k{ 0 }; next < triangleCount; ++k)
			{
				const uint32_t count{ (std::min)(counts[k % counts.size()], triangleCount - next) };
				StaticMeshMeshlet meshlet{};
				meshlet.vertexOffset = static_cast<uint32_t>(mesh.meshletVertices.size());
				meshlet.triangleOffset = static_cast<uint32_t>(mesh.meshletTriangles.size());
				std::vector<uint32_t> local{};
				for (uint32_t t{ next }; t < next + count; ++t)
				{
					uint32_t packed{ 0 };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						const uint32_t vertex{ mesh.indices[t * 3 + c] };
						const auto found{ std::find(local.begin(), local.end(), vertex) };
						const uint32_t index{ static_cast<uint32_t>(found - local.begin()) };
						if (found == local.end())
						{
							local.push_back(vertex);
						}
						packed |= index << (8 * c);
					}
					mesh.meshletTriangles.push_back(packed);
				}
				float lo[3]{ 1.0e30f, 1.0e30f, 1.0e30f };
				float hi[3]{ -1.0e30f, -1.0e30f, -1.0e30f };
				for (const uint32_t vertex : local)
				{
					for (uint32_t a{ 0 }; a < 3; ++a)
					{
						lo[a] = (std::min)(lo[a], mesh.vertices[vertex].position[a]);
						hi[a] = (std::max)(hi[a], mesh.vertices[vertex].position[a]);
					}
				}
				for (uint32_t a{ 0 }; a < 3; ++a)
				{
					meshlet.center[a] = 0.5f * (lo[a] + hi[a]);
				}
				float radius{ 0.0f };
				for (const uint32_t vertex : local)
				{
					float d2{ 0.0f };
					for (uint32_t a{ 0 }; a < 3; ++a)
					{
						const float d{ mesh.vertices[vertex].position[a] - meshlet.center[a] };
						d2 += d * d;
					}
					radius = (std::max)(radius, std::sqrt(d2));
				}
				meshlet.radius = radius * 1.001f + 1.0e-4f;
				meshlet.coneAxisCutoff = 0;
				meshlet.counts = static_cast<uint32_t>(local.size()) | (count << 8);
				mesh.meshletVertices.insert(mesh.meshletVertices.end(), local.begin(), local.end());
				mesh.meshlets.push_back(meshlet);
				next += count;
			}
			mesh.meshletLods = { StaticMeshMeshletLod{ .meshletOffset = 0, .meshletCount = static_cast<uint32_t>(mesh.meshlets.size()), .error = 0.0f } };
			return mesh;
		}
	}

	MeshletVisBufferTest::SwTileComparison MeshletVisBufferTest::RunSwTileComparison(const MeshletScene& scene,
		const Matrix44f& viewProj, const MeshletCullViewParams& view, const uint32_t width, const uint32_t height, const SwTileKernel kernel,
		const MeshletInstanceGpu* gpuRangeInstance)
	{
		SwTileComparison result{};
		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass swRaster{ *_device, *_shaders, *_psoCache };
		swRaster.SetScanline(kernel == SwTileKernel::Scanline);
		swRaster.SetWavePack(kernel == SwTileKernel::WavePack);
		MeshletCullViewParams cullView{ view };
		cullView.swClustersPerGroup = swRaster.SwClustersPerGroup();
		RenderGraph graph{ *_device, *_pool };
		// GPU 予約範囲 1 件の fixture。実生成と同じ追跡ハンドルへ、初期アップロードの後でレコードを供給する。
		rhi::BufferHandle instanceUpload{};
		if (gpuRangeInstance != nullptr)
		{
			EXPECT_EQ(scene.InstanceCount(), 1u);
			const_cast<MeshletScene&>(scene).FlushUploads(graph);
			const rhi::BufferDesc uploadDesc{ .sizeInBytes = sizeof(MeshletInstanceGpu),
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SwTileInstanceUpload" };
			instanceUpload = _device->CreateBuffer(uploadDesc);
			std::memcpy(_device->GetMappedAddress(instanceUpload), gpuRangeInstance, sizeof(MeshletInstanceGpu));
			const RGBufferHandle source{ graph.ImportBuffer(u8"SwTileInstanceUpload", instanceUpload, uploadDesc,
				rhi::PipelineAccess::CopySrc, rhi::PipelineAccess::CopySrc) };
			struct SeedData final { RGBufferReadAccess source{}; RGBufferWriteAccess target{}; };
			graph.AddComputePass<SeedData>(u8"SwTileInstanceSeed",
				[&](ComputePassBuilder& builder, SeedData& data)
				{
					data.source = builder.Read(source, rhi::PipelineAccess::CopySrc);
					data.target = builder.Write(scene.InstancesHandle(graph), rhi::PipelineAccess::CopyDst);
				},
				[](const RenderGraphRegistry& registry, const SeedData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(registry.GetBuffer(data.target), 0, registry.GetBuffer(data.source), 0, sizeof(MeshletInstanceGpu));
				});
		}
		cullView.swTileMarks = VisBufferSwRasterPass::CreateTileMarks(graph, width, height);
		cullView.swTileViewProj = viewProj;
		cullView.swTileWidth = width;
		cullView.swTileHeight = height;
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, cullView) };
		EXPECT_TRUE(outputs.swDispatchArgs.IsValid());
		std::array<RGTextureHandle, 12> textures{};
		RGBufferHandle tileMarks{};
		RGBufferHandle tileArgs{};
		for (uint32_t variant = 0; variant < result.payload.size(); ++variant)
		{
			swRaster.SetPartialTiles((variant & 1u) != 0 || variant == 4);
			const RGBufferHandle precomputedMarks{ variant == 1 || variant == 3 ? cullView.swTileMarks : RGBufferHandle{} };
			VisBufferOutput target{};
			if (variant < 2 || variant == 4)
			{
				target = hwRaster.AddPass(graph, width, height, scene, outputs, viewProj, true);
				swRaster.AddMergePass(graph, width, height, scene, outputs, viewProj, target, false, precomputedMarks);
			}
			else
			{
				target = hwRaster.CreateOutput(graph, width, height);
				swRaster.AddMergePass(graph, width, height, scene, outputs, viewProj, target, true, precomputedMarks);
				hwRaster.AddRasterToTargetPass(graph, scene, outputs, target, viewProj, true);
			}
			textures[variant * 2] = target.visBuffer;
			textures[variant * 2 + 1] = target.depth;
			if (variant == 1)
			{
				tileMarks = swRaster.LastTileMarksForTests();
				tileArgs = swRaster.LastTileArgsForTests();
			}
		}

		// 幅も高さも端数を使うため、読み戻しの行と各画像の先頭は RHI のコピー整列に従う。
		const auto layout{ rhi::ComputeTextureUploadLayout(kVisBufferFormat, width, height) };
		const uint64_t imageStride{ layout.slicePitchInBytes };
		const uint64_t countersOffset{ imageStride * textures.size() };
		const uint32_t tileCount{ ((width + 31) / 32) * ((height + 31) / 32) };
		const uint32_t markWords{ (tileCount + 31) / 32 };
		const uint64_t totalBytes{ countersOffset + 64 + uint64_t{ markWords } * 4 };
		EXPECT_TRUE(tileMarks.IsValid());
		EXPECT_TRUE(tileArgs.IsValid());
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwTileComparisonReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SwTileComparisonReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { RGBufferReadAccess counters{}; RGBufferReadAccess marks{}; RGBufferReadAccess args{}; };
		graph.AddComputePass<CopyData>(u8"SwTileComparisonCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (const RGTextureHandle texture : textures)
				{
					(void)builder.Read(graph.CreateSRV(texture), rhi::PipelineAccess::CopySrc);
				}
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				data.marks = builder.Read(tileMarks, rhi::PipelineAccess::CopySrc);
				data.args = builder.Read(tileArgs, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, textures, imageStride, countersOffset, markWords](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				for (uint32_t image = 0; image < textures.size(); ++image)
				{
					ctx.CopyTextureToBuffer(readback, imageStride * image, registry.GetTexture(textures[image]), 0, 0);
				}
				ctx.CopyBuffer(readback, countersOffset, registry.GetBuffer(data.counters), 0, 32);
				ctx.CopyBuffer(readback, countersOffset + 32, registry.GetBuffer(data.args), 0, 32);
				ctx.CopyBuffer(readback, countersOffset + 64, registry.GetBuffer(data.marks), 0, uint64_t{ markWords } * 4);
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());
		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* counters{ reinterpret_cast<const uint32_t*>(bytes + countersOffset) };
		result.live = counters[2];
		result.hwCount = counters[4];
		result.clearGroups = counters[8];
		result.mergeInstances = counters[13];
		for (uint32_t word = 0; word < markWords; ++word)
		{
			result.markedTiles += static_cast<uint32_t>(std::popcount(counters[16 + word]));
		}
		for (uint32_t variant = 0; variant < result.payload.size(); ++variant)
		{
			result.payload[variant].resize(size_t{ width } * height);
			result.depthBits[variant].resize(size_t{ width } * height);
			for (uint32_t y = 0; y < height; ++y)
			{
				std::memcpy(result.payload[variant].data() + size_t{ y } * width,
					bytes + imageStride * (variant * 2) + uint64_t{ y } * layout.rowPitchInBytes, size_t{ width } * 4);
				std::memcpy(result.depthBits[variant].data() + size_t{ y } * width,
					bytes + imageStride * (variant * 2 + 1) + uint64_t{ y } * layout.rowPitchInBytes, size_t{ width } * 4);
			}
		}
		// 球の印は頂点の印より広くてよいが、旧版と同じ順序で描いた画素と深度は完全一致しなければならない。
		EXPECT_EQ(result.payload[1], result.payload[4]) << "HW先行: cull印と頂点印の被覆/payload";
		EXPECT_EQ(result.payload[3], result.payload[5]) << "SW先行: cull印と頂点印の被覆/payload";
		EXPECT_EQ(result.depthBits[1], result.depthBits[4]) << "HW先行: cull印と頂点印の深度";
		EXPECT_EQ(result.depthBits[3], result.depthBits[5]) << "SW先行: cull印と頂点印の深度";
		_device->DestroyBuffer(readback);
		if (instanceUpload.IsValid()) { _device->DestroyBuffer(instanceUpload); }
		return result;
	}

	/**
	* 部分 clear/merge と描画順の比較。32px タイル境界・画面の四辺・端数サイズを含む疎な SW と、前後に重なる HW を描く。
	* 同じ pool で全画面に近い SW を描いてから疎な SW→SW0→別位置→元の位置を描き、古い深度や payload の残留も検査する。
	* 非同値深度では全面/部分・HW先行/SW先行の 4 出力が全画素でビット一致する。代表 1 件は GBV を有効にする。
	*/
	TEST_F(MeshletVisBufferGbvTest, SwRasterPartialTilesMatchFullAcrossFrames)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		constexpr uint32_t kWidth{ 257 }, kHeight{ 131 };
		RenderMeshData meshData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : meshData.vertices) { v.position[2] = 0.0f; }
		meshData.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
		meshData.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileQuad");
		_uploads->Flush();
		// 180 度回転を厳密な対角行列で表す。画面平行な面に微小な深度勾配を入れない。
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, -1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f projection{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f,
			static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
		const Matrix44f viewProj{ projection * worldToView };
		float projectionData[16];
		std::memcpy(projectionData, &projection, sizeof(projectionData));
		const auto atPixel = [&](const float x, const float y, const float width, const float height, const float z)
		{
			const float worldPerPixel{ 2.0f * (z + 2.0f) / (static_cast<float>(kHeight) * projectionData[5]) };
			// 平面の z 倍率も小さくする。1 のままだと分類用の maxScale が球を膨らませ、10px の面も HW に回る。
			return Matrix44f::FromScaleRotationTranslation(Vector3f{ width * worldPerPixel, height * worldPerPixel, std::min(width, height) * worldPerPixel },
				Quaternion::Identity, Vector3f{ (0.5f * kWidth - x) * worldPerPixel, (0.5f * kHeight - y) * worldPerPixel, z });
		};
		MeshFeature meshes{ *_device };
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < 11; ++i) { handles.push_back(meshes.AcquireMesh(_resource, { binding }, Matrix44f::Identity)); }
		MeshletScene scene{ *_device };
		const std::array<std::array<float, 2>, 9> centers{ {
			{ 0.5f, 0.5f }, { 256.5f, 0.5f }, { 0.5f, 130.5f }, { 256.5f, 130.5f },
			{ 32.0f, 32.0f }, { 96.0f, 64.0f }, { 128.0f, 64.0f }, { 224.0f, 96.0f }, { 256.0f, 96.0f } } };
		for (uint32_t frame = 0; frame < 5; ++frame)
		{
			SCOPED_TRACE(frame);
			meshes.SetTransform(handles[0], atPixel(128.5f, 65.5f, 514.0f, 262.0f, frame == 0 ? -0.5f : 20.0f));
			meshes.SetTransform(handles[1], atPixel(128.0f, 64.0f, 96.0f, 48.0f, 1.0f));
			for (uint32_t i = 0; i < centers.size(); ++i)
			{
				const float x{ frame == 3 ? std::fmod(centers[i][0] + 16.0f, static_cast<float>(kWidth)) : centers[i][0] };
				const float y{ frame == 3 ? std::fmod(centers[i][1] + 9.0f, static_cast<float>(kHeight)) : centers[i][1] };
				// 中央だけ HW の手前。他は HW の奥 = 合成が前後両方を判定する。
				const float z{ i == 6 ? -0.25f : (frame == 4 ? 3.0f : 2.0f) };
				meshes.SetTransform(handles[i + 2], atPixel(x, y, 10.0f, 10.0f, z));
			}
			scene.Update(meshes);
			MeshletCullViewParams view{};
			BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
			view.cameraPos = CameraPositionFromWorldToView(worldToView);
			view.viewForward = CameraForwardFromWorldToView(worldToView);
			view.lodScale = 0.5f * kHeight * projectionData[5];
			view.coneCullEnabled = false;
			view.swPixelThreshold = frame == 0 ? 1.0e6f : (frame == 2 ? 1.0e-6f : 16.0f);
			// 同じ全面/部分比較を矩形・スキャンライン・wave 詰めで通す。wave 詰めは SW0 と端数 9 クラスタを含む。
			const SwTileKernel kernel{ frame == 3 ? SwTileKernel::Scanline
				: ((frame == 2 || frame == 4) ? SwTileKernel::WavePack : SwTileKernel::Box) };
			const SwTileComparison images{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight, kernel) };
			EXPECT_GT(images.live, 0u);
			if (frame == 2)
			{
				EXPECT_EQ(images.live, images.hwCount) << "SW0 の前提";
				EXPECT_EQ(images.markedTiles, 0u);
				EXPECT_EQ(images.clearGroups, 0u);
				EXPECT_EQ(images.mergeInstances, 0u);
			}
			else
			{
				EXPECT_GT(images.live, images.hwCount) << "SW が描かれている前提";
				EXPECT_GT(images.markedTiles, 0u);
				constexpr uint32_t kTileCount{ ((kWidth + 31) / 32) * ((kHeight + 31) / 32) };
				if (frame == 0)
				{
					EXPECT_EQ(images.hwCount, 0u);
					EXPECT_EQ(images.markedTiles, kTileCount) << "前フレームで全タイルを使っておく";
				}
				else
				{
					EXPECT_EQ(images.live, 11u);
					EXPECT_EQ(images.hwCount, 2u) << "背景と中央の大クアッドだけ HW、9 枚の小クアッドは SW";
					EXPECT_LT(images.markedTiles, kTileCount) << "全面に退避せず部分処理を通す前提";
				}
			}
			for (uint32_t variant = 1; variant < 4; ++variant)
			{
				EXPECT_EQ(images.payload[0], images.payload[variant]) << "payload/被覆: variant " << variant;
				EXPECT_EQ(images.depthBits[0], images.depthBits[variant]) << "深度: variant " << variant;
			}
			if (frame == 1)
			{
				ASSERT_GT(images.hwCount, 0u);
				const uint32_t frontPayload{ images.payload[0][size_t{ 64 } * kWidth + 128] };
				const uint32_t behindPayload{ images.payload[0][size_t{ 64 } * kWidth + 96] };
				const uint32_t backgroundPayload{ images.payload[0][size_t{ 64 } * kWidth + 192] };
				ASSERT_NE(frontPayload, 0u);
				ASSERT_NE(behindPayload, 0u);
				ASSERT_NE(backgroundPayload, 0u);
				EXPECT_GE((frontPayload - 1) >> 7, images.hwCount) << "HW の手前にある SW が勝つ";
				EXPECT_LT((behindPayload - 1) >> 7, images.hwCount) << "HW の奥にある SW は隠れる";
				EXPECT_LT((backgroundPayload - 1) >> 7, images.hwCount);
				EXPECT_NE((behindPayload - 1) >> 7, (backgroundPayload - 1) >> 7)
					<< "2 枚の HW は中央前景と背景で、重なり位置に置いた 2 枚の小クアッドはいずれも SW";
				std::array<uint32_t, 4> edgeSwPixels{};
				uint32_t swPixels{ 0 };
				for (uint32_t y = 0; y < kHeight; ++y)
				{
					for (uint32_t x = 0; x < kWidth; ++x)
					{
						const uint32_t payload{ images.payload[0][size_t{ y } * kWidth + x] };
						if (payload == 0 || ((payload - 1) >> 7) < images.hwCount) { continue; }
						++swPixels;
						edgeSwPixels[0] += x == 0 ? 1u : 0u;
						edgeSwPixels[1] += x == kWidth - 1 ? 1u : 0u;
						edgeSwPixels[2] += y == 0 ? 1u : 0u;
						edgeSwPixels[3] += y == kHeight - 1 ? 1u : 0u;
					}
				}
				EXPECT_GT(swPixels, 100u);
				for (const uint32_t count : edgeSwPixels) { EXPECT_GT(count, 0u) << "画面の四辺にも SW の被覆が必要"; }
			}
		}
		for (const MeshHandle handle : handles) { meshes.ReleaseMesh(handle); }
	}

	/** 同値深度は Greater の先行勝者を保つ。部分処理はその契約を変えず、SW先行だけが勝者を SW に変える。 */
	TEST_F(MeshletVisBufferTest, SwRasterPartialTilesKeepDepthTieOrder)
	{
		if (!_device->SupportsInt64Atomics()) { GTEST_SKIP() << "この GPU は 64bit アトミック非対応。"; }
		constexpr uint32_t kWidth{ 257 }, kHeight{ 131 };
		RenderMeshData meshData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : meshData.vertices) { v.position[2] = 0.0f; }
		meshData.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
		meshData.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileTieQuad");
		_uploads->Flush();
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, -1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f viewProj{ Matrix44f::OrthographicReverseRh(0.5f * kWidth, 0.5f * kHeight, 1.0f, 3.0f) * worldToView };
		MeshFeature meshes{ *_device };
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		const MeshHandle large{ meshes.AcquireMesh(_resource, { binding }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 96.0f, 96.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		const MeshHandle smallHandle{ meshes.AcquireMesh(_resource, { binding }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 10.0f, 10.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		view.lodScale = 1.0f;
		view.orthoLod = true;
		view.coneCullEnabled = false;
		view.swPixelThreshold = 16.0f;
		const SwTileComparison images{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight) };
		ASSERT_EQ(images.live, 2u);
		ASSERT_EQ(images.hwCount, 1u);
		EXPECT_EQ(images.payload[0], images.payload[1]);
		EXPECT_EQ(images.payload[2], images.payload[3]);
		for (uint32_t variant = 1; variant < 4; ++variant)
		{
			EXPECT_EQ(images.depthBits[0], images.depthBits[variant]);
		}
		const size_t center{ size_t{ kHeight / 2 } * kWidth + kWidth / 2 };
		ASSERT_NE(images.payload[0][center], 0u);
		ASSERT_NE(images.payload[2][center], 0u);
		EXPECT_LT((images.payload[0][center] - 1) >> 7, images.hwCount) << "HW先行は同値の HW を保持";
		EXPECT_GE((images.payload[2][center] - 1) >> 7, images.hwCount) << "SW先行は同値の SW を保持";
		meshes.ReleaseMesh(smallHandle);
		meshes.ReleaseMesh(large);
	}

	/** near と w=0 をまたぐ SW 面では tile mark を安全側へ倒しても、全面処理と同じクリップ済みの絵になる。 */
	TEST_F(MeshletVisBufferTest, SwRasterPartialTilesMatchFullAcrossNearPlane)
	{
		if (!_device->SupportsInt64Atomics()) { GTEST_SKIP() << "この GPU は 64bit アトミック非対応。"; }
		constexpr uint32_t kWidth{ 129 }, kHeight{ 67 };
		RenderMeshData meshData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : meshData.vertices) { v.position[2] = 0.0f; }
		meshData.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
		meshData.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileNearQuad");
		_uploads->Flush();
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, -1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f projection{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f,
			static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
		const Matrix44f viewProj{ projection * worldToView };
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.3f, 0.3f, 0.3f }, Quaternion::FromRotationX(1.22f), Vector3f{ 0.0f, 0.0f, -1.9f })) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float projectionData[16];
		std::memcpy(projectionData, &projection, sizeof(projectionData));
		view.lodScale = 0.5f * kHeight * projectionData[5];
		view.coneCullEnabled = false;
		view.swPixelThreshold = 1.0e9f;
		const SwTileComparison images{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight) };
		ASSERT_EQ(images.live, 1u);
		ASSERT_EQ(images.hwCount, 0u) << "near 交差の面を SW に通す前提";
		EXPECT_EQ(images.markedTiles, ((kWidth + 31) / 32) * ((kHeight + 31) / 32)) << "near 交差は全タイルを安全側にマーク";
		EXPECT_GT(std::count_if(images.payload[0].begin(), images.payload[0].end(), [](const uint32_t payload) { return payload != 0; }), 0);
		for (uint32_t variant = 1; variant < 4; ++variant)
		{
			EXPECT_EQ(images.payload[0], images.payload[variant]);
			EXPECT_EQ(images.depthBits[0], images.depthBits[variant]);
		}
		meshes.ReleaseMesh(handle);
	}

	/** 風・スキン・ビルボードは静的なクラスタ球から頂点が動く。保守的な全タイル退避でも旧版の絵を保つ。 */
	TEST_F(MeshletVisBufferTest, SwRasterCullTilesCoverDeformedVertices)
	{
		if (!_device->SupportsInt64Atomics()) { GTEST_SKIP() << "この GPU は 64bit アトミック非対応。"; }
		constexpr uint32_t kWidth{ 129 }, kHeight{ 67 };
		constexpr uint32_t kTileCount{ ((kWidth + 31) / 32) * ((kHeight + 31) / 32) };
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, -1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f projection{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f,
			static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
		const Matrix44f viewProj{ projection * worldToView };
		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float projectionData[16];
		std::memcpy(projectionData, &projection, sizeof(projectionData));
		view.lodScale = 0.5f * kHeight * projectionData[5];
		view.coneCullEnabled = false;
		view.swPixelThreshold = 1.0e9f;
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		for (uint32_t deformation = 0; deformation < 3; ++deformation)
		{
			SCOPED_TRACE(deformation); // 0 = 風、1 = スキン済み頂点、2 = ビルボード
			RenderMeshData meshData{ MakeQuadMesh() };
			for (StaticMeshVertex& vertex : meshData.vertices) { vertex.position[2] = 0.0f; }
			meshData.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
			meshData.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
			if (deformation == 0) { meshData.foliageVertices.resize(meshData.vertices.size()); }
			BuildMeshlets(meshData);
			StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileDeformedQuad") };
			StaticMeshRenderResource deformedResource{};
			if (deformation == 1)
			{
				// スキニング済みと同じ量子化頂点形式。全頂点を右へずらし、静的 VB のまま描いた成功を防ぐ。
				for (StaticMeshVertex& vertex : meshData.vertices) { vertex.position[0] += 0.75f; }
				meshData.boundsMin += Vector3f{ 0.75f, 0.0f, 0.0f };
				meshData.boundsMax += Vector3f{ 0.75f, 0.0f, 0.0f };
				deformedResource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileSkinnedVertices");
			}
			_uploads->Flush();
			MeshFeature meshes{ *_device };
			MeshletScene scene{ *_device };
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.4f, 0.4f, 0.4f },
				deformation == 2 ? Quaternion::FromRotationY(1.0f) : Quaternion::Identity, Vector3f::Zero) };
			MeshHandle handle{};
			GpuInstanceRange range{};
			MeshletInstanceGpu impostorRecord{};
			if (deformation == 2)
			{
				// 通常のインポスタは Masked で HW に回る。ここでは opaque の GPU 範囲で SW の頂点フックと退避を直接検査する。
				MeshMaterialBinding impostorBinding{ binding };
				impostorBinding.twoSided = true; // ビルボードの基底で表裏が反転しても、頂点フック後の被覆を検査する。
				GpuInstanceRangeTemplate rangeTemplate{};
				range = scene.AcquireGpuInstanceRange(resource, Span<const MeshMaterialBinding>{ &impostorBinding, 1 }, 1, 0, rangeTemplate);
				ASSERT_TRUE(range.IsValid());
				ASSERT_EQ(range.baseSlot, 0u);
				std::memcpy(impostorRecord.model, &transform, sizeof(transform));
				impostorRecord.meshIndex = rangeTemplate.meshIndex;
				impostorRecord.slotTableOffset = rangeTemplate.slotTableOffset;
				impostorRecord.flags = rangeTemplate.baseFlags; // 最初は頂点フック無しの比較基準。
				scene.SetImpostorView(view.cameraPos, 1);
			}
			else
			{
				handle = meshes.AcquireMesh(resource, { binding }, transform);
				scene.Update(meshes);
			}
			FoliageWindParams wind{};
			wind.strength = 0.0f;
			scene.SetFoliageWind(wind);
			const SwTileKernel kernel{ deformation == 0 ? SwTileKernel::Scanline : SwTileKernel::WavePack };
			const SwTileComparison original{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight, kernel,
				deformation == 2 ? &impostorRecord : nullptr) };
			EXPECT_GT(std::count_if(original.payload[0].begin(), original.payload[0].end(), [](const uint32_t value) { return value != 0; }), 16);
			if (deformation == 0)
			{
				wind.strength = 8.0f;
				wind.gust = 0.0f;
				wind.time = 0.73f;
				scene.SetFoliageWind(wind);
				ASSERT_NE(scene.FindInstanceRecord(handle)->flags & 0x20u, 0u);
			}
			else if (deformation == 1)
			{
				meshes.SetSkinnedFrameState(handle, deformedResource.VertexSrv(), resource.VertexSrv(), Vector3f{ 0.375f, 0.0f, 0.0f }, 1.1f);
				scene.Update(meshes);
				ASSERT_NE(scene.FindInstanceRecord(handle)->flags & 0x8u, 0u);
			}
			else
			{
				impostorRecord.flags |= 0x40u;
			}
			const SwTileComparison deformed{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight, kernel,
				deformation == 2 ? &impostorRecord : nullptr) };
			ASSERT_EQ(deformed.live, 1u);
			ASSERT_EQ(deformed.hwCount, 0u);
			EXPECT_EQ(deformed.markedTiles, kTileCount) << "変形のフラグは静的な球の投影を使わず全画面へ退避";
			EXPECT_GT(std::count_if(deformed.payload[0].begin(), deformed.payload[0].end(), [](const uint32_t value) { return value != 0; }), 16);
			EXPECT_NE(original.payload[0], deformed.payload[0]) << "変形前と同じ頂点を描くだけの偽陽性を防ぐ";
			for (uint32_t variant = 1; variant < deformed.payload.size(); ++variant)
			{
				EXPECT_EQ(deformed.payload[0], deformed.payload[variant]);
				EXPECT_EQ(deformed.depthBits[0], deformed.depthBits[variant]);
			}
			if (deformation == 2) { scene.ReleaseGpuInstanceRange(range); }
			else { meshes.ReleaseMesh(handle); }
			deformedResource.Destroy(*_device);
			resource.Destroy(*_device);
		}
	}

	/** 階層経路の SW 分類も同じマークを出す。木を持つメッシュで、平坦経路と被覆・payload・深度が一致する。 */
	TEST_F(MeshletVisBufferTest, SwRasterCullTilesMatchAcrossHierarchyPaths)
	{
		if (!_device->SupportsInt64Atomics()) { GTEST_SKIP() << "この GPU は 64bit アトミック非対応。"; }
		constexpr uint32_t kWidth{ 129 }, kHeight{ 67 };
		RenderMeshData meshData{ MakeBumpyGrid(32) };
		BuildMeshlets(meshData);
		ASSERT_FALSE(meshData.meshletHierarchy.empty());
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwTileHierarchyGrid");
		_uploads->Flush();
		ASSERT_NE(_resource.MeshletHierarchyOffsetBytes(), 0u);
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.3f, 0.3f, 0.3f }, Quaternion::Identity, Vector3f::Zero)) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, -1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f projection{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f,
			static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
		const Matrix44f viewProj{ projection * worldToView };
		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float projectionData[16];
		std::memcpy(projectionData, &projection, sizeof(projectionData));
		view.lodScale = 0.5f * kHeight * projectionData[5];
		view.lodPixelThreshold = 1.0f;
		view.coneCullEnabled = false;
		view.swPixelThreshold = 1.0e9f;
		const SwTileComparison flat{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight) };
		ASSERT_GT(flat.live, 0u);
		ASSERT_EQ(flat.hwCount, 0u);
		EXPECT_GT(std::count_if(flat.payload[0].begin(), flat.payload[0].end(), [](const uint32_t value) { return value != 0; }), 16);
		EXPECT_GT(flat.markedTiles, 0u);
		EXPECT_LT(flat.markedTiles, ((kWidth + 31) / 32) * ((kHeight + 31) / 32));
		for (const uint32_t hierarchy : { 1u, 2u })
		{
			SCOPED_TRACE(hierarchy);
			view.hierarchyCull = hierarchy;
			const SwTileComparison tree{ RunSwTileComparison(scene, viewProj, view, kWidth, kHeight) };
			EXPECT_EQ(tree.live, flat.live);
			EXPECT_EQ(tree.hwCount, flat.hwCount);
			EXPECT_EQ(tree.markedTiles, flat.markedTiles);
			for (uint32_t variant = 0; variant < tree.payload.size(); ++variant)
			{
				EXPECT_EQ(tree.payload[variant], flat.payload[0]);
				EXPECT_EQ(tree.depthBits[variant], flat.depthBits[0]);
			}
		}
		meshes.ReleaseMesh(handle);
	}

	MeshletVisBufferTest::SwWavePackComparison MeshletVisBufferTest::RunSwWavePackComparison(const MeshletScene& scene,
		const Matrix44f& viewProj, const MeshletCullViewParams& poisonView, const MeshletCullViewParams& view, const uint32_t size,
		const bool forceClipPath, const SwVariant variant)
	{
		SwWavePackComparison result{};
		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass oldRaster{ *_device, *_shaders, *_psoCache };
		VisBufferSwRasterPass newRaster{ *_device, *_shaders, *_psoCache };
		newRaster.SetWavePack(variant == SwVariant::WavePack);
		newRaster.SetScanline(variant == SwVariant::Scanline);
		oldRaster.SetForceClipPathForTests(forceClipPath);
		newRaster.SetForceClipPathForTests(forceClipPath);
		EXPECT_EQ(oldRaster.SwClustersPerGroup(), 1u);
		EXPECT_EQ(newRaster.SwClustersPerGroup(), variant == SwVariant::WavePack ? kVisBufferSwPackClustersPerGroup : 1u);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		const uint64_t imageBytes{ uint64_t{ size } * size * 4 };
		const uint64_t listBytes{ uint64_t{ capacity } * 8 };
		// [旧 payload | 旧 深度 | 新 payload | 新 深度 | counters 32B | SW の起動引数 16B | 新版のカリングの密リスト]
		const uint64_t tailOffset{ imageBytes * 4 };
		const uint64_t totalBytes{ tailOffset + 48 + listBytes };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwWavePackReadback" }) };
		const auto importReadback = [&](RenderGraph& graph)
		{
			return graph.ImportBuffer(u8"SwWavePackReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
		};
		for (uint32_t pass{ 0 }; pass < 2; ++pass)
		{
			const bool wavePack{ pass == 1 };
			// 先に全受理・分類なしのカリングで、同じプールの密リストを空きでない値で埋める(SW 区画の後ろを読む故障が見えるように)。
			{
				RenderGraph graph{ *_device, *_pool };
				const MeshletCullOutputs poison{ cull.AddPasses(graph, scene, poisonView) };
				const RGBufferHandle readbackHandle{ importReadback(graph) };
				struct PoisonData { RGBufferReadAccess list{}; };
				graph.AddComputePass<PoisonData>(u8"SwWavePackPoisonCopy",
					[&](ComputePassBuilder& builder, PoisonData& data)
					{
						data.list = builder.Read(poison.visibleList, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, tailOffset, listBytes](const RenderGraphRegistry& registry, const PoisonData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, tailOffset + 48, registry.GetBuffer(data.list), 0, listBytes);
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());
			}
			RenderGraph graph{ *_device, *_pool };
			MeshletCullViewParams cullView{ view };
			cullView.swClustersPerGroup = (wavePack ? newRaster : oldRaster).SwClustersPerGroup();
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, cullView) };
			EXPECT_TRUE(outputs.swDispatchArgs.IsValid()) << "hybrid の 2 区画になっていない";
			const VisBufferOutput hybrid{ hwRaster.AddPass(graph, size, size, scene, outputs, viewProj, true) };
			(wavePack ? newRaster : oldRaster).AddMergePass(graph, size, size, scene, outputs, viewProj, hybrid);
			const RGBufferHandle readbackHandle{ importReadback(graph) };
			struct CopyData
			{
				RGBufferReadAccess counters{};
				RGBufferReadAccess swArgs{};
				RGBufferReadAccess list{};
				RGTextureSRV vis{};
				RGTextureSRV depth{};
			};
			graph.AddComputePass<CopyData>(u8"SwWavePackCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					data.swArgs = builder.Read(outputs.swDispatchArgs, rhi::PipelineAccess::CopySrc);
					data.list = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
					data.vis = builder.Read(graph.CreateSRV(hybrid.visBuffer), rhi::PipelineAccess::CopySrc);
					data.depth = builder.Read(graph.CreateSRV(hybrid.depth), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, imageBytes, tailOffset, listBytes, pass, visTex = hybrid.visBuffer, depthTex = hybrid.depth](
					const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, imageBytes * (pass * 2 + 0), registry.GetTexture(visTex), 0, 0);
					ctx.CopyTextureToBuffer(readback, imageBytes * (pass * 2 + 1), registry.GetTexture(depthTex), 0, 0);
					ctx.CopyBuffer(readback, tailOffset, registry.GetBuffer(data.counters), 0, 32);
					ctx.CopyBuffer(readback, tailOffset + 32, registry.GetBuffer(data.swArgs), 0, 12);
					ctx.CopyBuffer(readback, tailOffset + 48, registry.GetBuffer(data.list), 0, listBytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* oldPayload{ reinterpret_cast<const uint32_t*>(bytes) };
		const auto* oldDepth{ reinterpret_cast<const uint32_t*>(bytes + imageBytes) };
		const auto* newPayload{ reinterpret_cast<const uint32_t*>(bytes + imageBytes * 2) };
		const auto* newDepth{ reinterpret_cast<const uint32_t*>(bytes + imageBytes * 3) };
		const auto* tail{ reinterpret_cast<const uint32_t*>(bytes + tailOffset) };
		result.live = (std::min)(tail[2], capacity);
		result.hwCount = tail[4];
		const uint32_t launchedGroups{ tail[8] * tail[9] * tail[10] };
		const uint32_t* const list{ tail + 12 };
		const uint64_t launchedEnd{ (std::min)(uint64_t{ capacity },
			uint64_t{ result.hwCount } + uint64_t{ launchedGroups } * newRaster.SwClustersPerGroup()) };
		for (uint64_t slot{ result.live }; slot < launchedEnd; ++slot)
		{
			result.staleAfterSw += list[slot * 2 + 1] != 0xFFFFFFFFu ? 1u : 0u;
		}
		std::vector<uint32_t> swInstances{}; // SW の画素を描いたインスタンス(前提の確認用。新版のカリングの密リストで引く = 旧版と同じ並び)
		for (uint64_t i{ 0 }; i < uint64_t{ size } * size; ++i)
		{
			if (oldPayload[i] != 0 && ((oldPayload[i] - 1) >> 7) >= result.hwCount)
			{
				++result.swPixels;
				((i % size) < size / 2 ? result.swPixelsLeft : result.swPixelsRight) += 1u;
				result.maxTriangleIndex = (std::max)(result.maxTriangleIndex, (oldPayload[i] - 1) & 127u);
				const uint32_t slot{ (oldPayload[i] - 1) >> 7 };
				if (slot < capacity)
				{
					swInstances.push_back(list[slot * 2]);
				}
			}
			result.payloadMismatch += oldPayload[i] != newPayload[i] ? 1u : 0u;
			result.depthMismatch += oldDepth[i] != newDepth[i] ? 1u : 0u;
		}
		std::sort(swInstances.begin(), swInstances.end());
		result.swInstances = static_cast<uint32_t>(std::unique(swInstances.begin(), swInstances.end()) - swInstances.begin());
		std::printf("[swwavepack] %s clip %u 生存 %u(HW 担当 %u)SW の起動 %u グループ / SW の画素 %u(インスタンス %u)/ 区画の後ろの古い値 %u / 不一致 payload %u 深度 %u\n",
			variant == SwVariant::WavePack ? "wave 詰め" : "スキャンライン", forceClipPath ? 1u : 0u, result.live, result.hwCount, launchedGroups, result.swPixels, result.swInstances, result.staleAfterSw,
			result.payloadMismatch, result.depthMismatch);
		_device->DestroyBuffer(readback);
		return result;
	}

	/**
	* SW ラスタの wave 詰めのテストのシーン: 三角形の数が 1・2・17・31・32・33・63・64・65・96・127・128 のクラスタを混ぜた格子を、
	* 大きさ・鏡映・両面(裏向き)を変えて置き、背景の大きい板 1 枚だけを HW 担当にする。tinyColumns × tinyRows の小さい格子で
	* SW 担当の数を増やし、offscreen 個を視錐台の外(カメラの後ろ)へ置く(全受理のカリングだけが生かす = 密リストを埋める側)。
	*/
	namespace
	{
	struct SwWavePackScene final
	{
		std::vector<MeshHandle> handles{};
		Matrix44f viewProj{};
		MeshletCullViewParams poisonView{};
		MeshletCullViewParams view{};
	};
	void BuildSwWavePackScene(MeshFeature& meshes, StaticMeshRenderResource& grid, StaticMeshRenderResource& quad,
		const MeshMaterialBinding& binding, const uint32_t size, const uint32_t tinyColumns, const uint32_t tinyRows,
		const uint32_t offscreen, SwWavePackScene& out)
	{
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		out.viewProj = viewToClip * worldToView;
		MeshMaterialBinding twoSided{ binding };
		twoSided.twoSided = true;
		const auto add = [&](StaticMeshRenderResource& resource, const MeshMaterialBinding& b, const Vector3f scale,
			const Quaternion rotation, const Vector3f position)
		{
			out.handles.push_back(meshes.AcquireMesh(resource, { b }, Matrix44f::FromScaleRotationTranslation(scale, rotation, position)));
		};
		add(quad, binding, Vector3f{ 120.0f, 120.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 30.0f }); // HW 担当の背景(小さい格子の束より奥)
		add(quad, binding, Vector3f{ 0.3f, 0.3f, 1.0f }, Quaternion::Identity, Vector3f{ -1.5f, 1.0f, 6.0f }); // SW 担当の 1 クラスタ(数を 4 の倍数からずらす)
		add(grid, binding, Vector3f{ 0.6f, 0.6f, 0.6f }, Quaternion::Identity, Vector3f{ -0.9f, 0.6f, 2.0f });
		add(grid, binding, Vector3f{ -0.5f, 0.5f, 0.5f }, Quaternion::Identity, Vector3f{ 0.9f, 0.5f, 3.0f }); // 鏡映
		add(grid, twoSided, Vector3f{ 0.5f, 0.5f, 0.5f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.9f, -0.6f, 2.5f }); // 両面の裏
		add(grid, binding, Vector3f{ 0.4f, 0.4f, 0.4f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ -0.9f, -0.6f, 2.5f }); // 片面の裏(描かない)
		for (uint32_t y{ 0 }; y < tinyRows; ++y)
		{
			for (uint32_t x{ 0 }; x < tinyColumns; ++x)
			{
				add(grid, (x + y) % 5 == 0 ? twoSided : binding, Vector3f{ 0.05f, 0.05f, 0.05f }, Quaternion::Identity,
					Vector3f{ -1.7f + 3.2f * static_cast<float>(x) / static_cast<float>(tinyColumns),
						-1.6f + 3.2f * static_cast<float>(y) / static_cast<float>(tinyRows), 1.0f + 0.003f * static_cast<float>(x + y) }); // 板の束より手前(距離 3 前後 = 三角形は 1 画素弱)
			}
		}
		for (uint32_t i{ 0 }; i < offscreen; ++i)
		{
			add(grid, binding, Vector3f{ 0.05f, 0.05f, 0.05f }, Quaternion::Identity, Vector3f{ 0.1f * static_cast<float>(i), 0.0f, -20.0f });
		}

		for (float(&plane)[4] : out.poisonView.frustumPlanes)
		{
			plane[3] = 1.0e9f;
		}
		out.poisonView.cameraPos = CameraPositionFromWorldToView(worldToView);
		out.poisonView.viewForward = CameraForwardFromWorldToView(worldToView);
		out.poisonView.coneCullEnabled = false;
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		out.poisonView.lodScale = 0.5f * static_cast<float>(size) * m[5];
		out.poisonView.lodPixelThreshold = 0.0f;
		out.poisonView.swPixelThreshold = 150.0f; // 背景の板(投影半径 ~1,000px 超)だけ HW
		out.view = out.poisonView;
		BuildMeshletFrustumPlanes(out.viewProj, out.view.frustumPlanes);
		// 視錐台の 1 枚を「ワールドの x <= 0.5」(内向きの法線)に替え、画面に写る右寄りの板を落とす。埋める側(全受理・同じ分類)の
		// 密リストでは、それらが SW 区画の後ろに SW 担当として残る = 区画の後ろを読むと画面に写る古いクラスタが描かれて落ちる。
		out.view.frustumPlanes[0][0] = -1.0f;
		out.view.frustumPlanes[0][1] = 0.0f;
		out.view.frustumPlanes[0][2] = 0.0f;
		out.view.frustumPlanes[0][3] = 0.5f;
	}
	}

	/**
	* **SW ラスタの wave 詰め**(`r.VisBuffer.SwRaster.WavePack`。Docs/Design/RenderPipeline.md §2-1-l)は旧版(1 グループ 1 クラスタ)と
	* VisBuffer・深度がバイト一致する(三角形の数を混ぜた格子 ~300 個。SW 担当を 4,096 × 4 個超 = 詰めた版の起動も 2D タイル化する)。
	* 近道を使わない near クリップの経路(SetForceClipPathForTests)も同じく比べる(本番の hybrid では near をまたぐクラスタは投影半径が
	* 大きく HW に回るので、経路を強制しないと通らない)。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterWavePackMatchesPerClusterKernel)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		const std::vector<uint32_t> counts{ 1, 31, 32, 33, 64, 96, 128, 2, 63, 65, 127, 17 };
		RenderMeshData gridData{ MakeSizedClusterGrid(48, counts) };
		std::vector<uint32_t> seen{};
		for (const StaticMeshMeshlet& meshlet : gridData.meshlets)
		{
			ASSERT_LE(meshlet.counts & 0xFFu, 128u) << "前提: クラスタの頂点が 128 以下";
			seen.push_back((meshlet.counts >> 8) & 0xFFu);
		}
		for (const uint32_t count : counts)
		{
			ASSERT_NE(std::find(seen.begin(), seen.end(), count), seen.end()) << "前提: 三角形 " << count << " のクラスタがある";
		}
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"SwWavePackGrid");
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"SwWavePackQuad") };
		_uploads->Flush();

		constexpr uint32_t kSize{ 512 };
		MeshFeature meshes{ *_device };
		SwWavePackScene setup{};
		BuildSwWavePackScene(meshes, _resource, quadResource, MakeDefaultBinding(), kSize, 30, 15, 60, setup);
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		for (const bool clipPath : { false, true })
		{
			const SwWavePackComparison r{ RunSwWavePackComparison(scene, setup.viewProj, setup.poisonView, setup.view, kSize, clipPath) };
			ASSERT_GT(r.hwCount, 0u) << "前提: HW 担当がある(SW 区画の先頭が 0 でない)";
			ASSERT_GT(r.live - r.hwCount, 4u * 4096u) << "前提: 詰めた版の起動が 2D タイル化する数の SW 担当";
			ASSERT_NE((r.live - r.hwCount) % kVisBufferSwPackClustersPerGroup, 0u) << "前提: 最後のグループが端数";
			ASSERT_GT(r.staleAfterSw, 0u) << "前提: SW 区画の後ろ(起動範囲の中)に古いクラスタが残っている";
			ASSERT_GT(r.swPixels, kSize * kSize / 8) << "前提: SW 担当のクラスタが十分な画素を描いている";
			ASSERT_EQ(r.maxTriangleIndex, 127u) << "前提: 128 三角形のクラスタの最後の三角形まで描かれている";
			ASSERT_GT(r.swInstances, 100u) << "前提: 小さい格子の束(SW 担当の大半)が画面に写っている";
			EXPECT_EQ(r.payloadMismatch, 0u) << "wave 詰めと旧版で payload が一致しない(clip " << clipPath << ")";
			EXPECT_EQ(r.depthMismatch, 0u) << "wave 詰めと旧版で深度がビット一致しない(clip " << clipPath << ")";
		}

		for (const MeshHandle handle : setup.handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		quadResource.Destroy(*_device);
	}

	/**
	* **SW ラスタのスキャンライン版**(`r.VisBuffer.SwRaster.Scanline`。Docs/Design/RenderPipeline.md §2-1-l)は hybrid の SW 区画で矩形版と
	* VisBuffer・深度がバイト一致する。場面は wave 詰めのテストと同じ(三角形の数を混ぜた格子・鏡映・両面の裏・SW 担当 2.7 万)。
	* SW 担当のしきい値 150px なので、手前の大きい格子(三角形の x 幅が数〜数十画素)もスキャンライン版で描かれる。near クリップの経路も。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterScanlineMatchesPerClusterKernel)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		const std::vector<uint32_t> counts{ 1, 31, 32, 33, 64, 96, 128, 2, 63, 65, 127, 17 };
		RenderMeshData gridData{ MakeSizedClusterGrid(48, counts) };
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"SwScanlineGrid");
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"SwScanlineQuad") };
		_uploads->Flush();

		constexpr uint32_t kSize{ 512 };
		MeshFeature meshes{ *_device };
		SwWavePackScene setup{};
		BuildSwWavePackScene(meshes, _resource, quadResource, MakeDefaultBinding(), kSize, 30, 15, 60, setup);
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		for (const bool clipPath : { false, true })
		{
			const SwWavePackComparison r{ RunSwWavePackComparison(scene, setup.viewProj, setup.poisonView, setup.view, kSize, clipPath,
				SwVariant::Scanline) };
			ASSERT_GT(r.hwCount, 0u) << "前提: HW 担当がある";
			ASSERT_GT(r.swPixels, kSize * kSize / 8) << "前提: SW 担当のクラスタが十分な画素を描いている";
			ASSERT_EQ(r.maxTriangleIndex, 127u) << "前提: 128 三角形のクラスタの最後の三角形まで描かれている";
			EXPECT_EQ(r.payloadMismatch, 0u) << "スキャンライン版と矩形版で payload が一致しない(clip " << clipPath << ")";
			EXPECT_EQ(r.depthMismatch, 0u) << "スキャンライン版と矩形版で深度がビット一致しない(clip " << clipPath << ")";
		}

		for (const MeshHandle handle : setup.handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		quadResource.Destroy(*_device);
	}

	/**
	* SW ラスタの wave 詰めを GPU-based validation 付きで。詰めた後は 1 つの wave に別クラスタの資源の index が混ざる。頂点・メッシュレットの
	* バッファが別の 2 つのメッシュ(どちらも 3 クラスタ)を交互に並べ、1 グループ 4 クラスタの中に必ず両方が入るようにして、資源が混ざった
	* wave で GBV のエラーが無いことと旧版とのバイト一致を見る(小さいシーン = GBV は遅い)。
	* **nonuniform の付け忘れの検出は保証しない**: 詰めた版から nonuniform を外す故障を入れても、RTX 3070(ドライバ 576.02)の GBV は
	* エラーを出さず、このテストは通った(Docs/Design/RenderPipeline.md §2-1-l)。
	*/
	TEST_F(MeshletVisBufferGbvTest, SwRasterWavePackNonUniformAndMatches)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		RenderMeshData gridA{ MakeSizedClusterGrid(8, { 33, 64, 31 }) };  // 128 三角形 = 3 クラスタ
		RenderMeshData gridB{ MakeSizedClusterGrid(6, { 1, 40, 31 }) };   // 72 三角形 = 3 クラスタ
		ASSERT_EQ(gridA.meshlets.size(), 3u);
		ASSERT_EQ(gridB.meshlets.size(), 3u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridA, u8"SwWavePackGbvGridA");
		StaticMeshRenderResource resourceB{ StaticMeshRenderResource::Create(*_device, *_uploads, gridB, u8"SwWavePackGbvGridB") };
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"SwWavePackGbvQuad") };
		_uploads->Flush();

		constexpr uint32_t kSize{ 256 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		handles.push_back(meshes.AcquireMesh(quadResource, { binding }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 40.0f, 40.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 9.0f }))); // HW 担当の背景
		// A と B を交互に(A と B は画面の左右の半分に分かれる。どちらも SW で描かれていることを半分ずつ数えて確かめる)。
		for (uint32_t i{ 0 }; i < 16; ++i)
		{
			const bool isA{ (i % 2) == 0 };
			const float row{ static_cast<float>(i / 2) };
			const float x{ isA ? -1.2f : 0.6f };
			handles.push_back(meshes.AcquireMesh(isA ? _resource : resourceB, { binding }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.6f, 0.6f, 0.6f }, Quaternion::Identity, Vector3f{ x, -1.6f + 0.45f * row, 4.0f + 0.01f * row })));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletCullViewParams poisonView{};
		for (float(&plane)[4] : poisonView.frustumPlanes)
		{
			plane[3] = 1.0e9f;
		}
		poisonView.cameraPos = CameraPositionFromWorldToView(worldToView);
		poisonView.viewForward = CameraForwardFromWorldToView(worldToView);
		poisonView.coneCullEnabled = false;
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		poisonView.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
		poisonView.lodPixelThreshold = 0.0f;
		MeshletCullViewParams view{ poisonView };
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.swPixelThreshold = 150.0f; // 背景の板だけ HW

		const SwWavePackComparison r{ RunSwWavePackComparison(scene, viewProj, poisonView, view, kSize, false) };
		ASSERT_EQ(r.hwCount, 1u) << "前提: 背景の板だけが HW 担当";
		ASSERT_EQ(r.live, 1u + 16u * 3u) << "前提: A と B の全クラスタが SW 担当";
		ASSERT_GT(r.swPixelsLeft, 500u) << "前提: 画面の左半分(A か B)が SW で描かれている";
		ASSERT_GT(r.swPixelsRight, 500u) << "前提: 画面の右半分(A か B)が SW で描かれている";
		EXPECT_EQ(r.payloadMismatch, 0u);
		EXPECT_EQ(r.depthMismatch, 0u);

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		quadResource.Destroy(*_device);
		resourceB.Destroy(*_device);
	}

	/**
	* SW ラスタの wave 詰めを cook 済みの実アセット(Sandbox の Intermediate/Cooked。名前順の先頭から meshlet 付きの非ページ化メッシュ
	* 96 個 × 6 つの距離)で旧版と比べる。DAG の切り口(既定の T 0.8)と既定の SW のしきい値 8px で、実際の三角形数の分布のクラスタを SW に回す。
	* Cooked ディレクトリが無い環境(CI 等)は SKIP(MeshletCookedAssetAudit と同じ)。
	*/
	TEST_F(MeshletVisBufferTest, SwRasterWavePackMatchesOnCookedAssets)
	{
		if (!_device->SupportsInt64Atomics())
		{
			GTEST_SKIP() << "この GPU は 64bit アトミック非対応。";
		}
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		std::vector<std::filesystem::path> files{};
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() == L".znasset")
			{
				files.push_back(entry.path());
			}
		}
		std::sort(files.begin(), files.end());
		std::vector<StaticMeshRenderResource> resources{};
		std::vector<float> radii{};
		for (const std::filesystem::path& path : files)
		{
			if (resources.size() >= 96)
			{
				break;
			}
			RenderMeshData meshData{};
			if (!ReadMeshAssetFile(path.u8string().c_str(), meshData) || meshData.meshletLods.empty() || meshData.meshlets.empty()
				|| meshData.meshletCullInfo.empty())
			{
				continue;
			}
			const Vector3f extent{ (meshData.boundsMax - meshData.boundsMin) * 0.5f };
			const float radius{ std::sqrt(extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ()) };
			if (!(radius > 1.0e-3f) || !(radius < 1.0e4f))
			{
				continue;
			}
			resources.push_back(StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"SwWavePackCooked"));
			if (!resources.back().HasMeshlets())
			{
				resources.back().Destroy(*_device);
				resources.pop_back();
				continue;
			}
			radii.push_back(radius);
		}
		_uploads->Flush();
		ASSERT_GE(resources.size(), 8u) << "前提: meshlet 付きの cooked メッシュが 8 個以上ある";

		// 8 列に並べ、各メッシュを半径 1 に正規化して手前から奥へ(近いものは HW、遠いものは SW に回る)。
		constexpr uint32_t kSize{ 1024 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		// 画面を 8 × 6 のマスに分け、各メッシュを 3 つの距離(手前は HW と SW が混ざり、奥ほど SW)に置く。
		for (size_t i{ 0 }; i < resources.size(); ++i)
		{
			const float scale{ 1.0f / radii[i] };
			const float column{ static_cast<float>(i % 8) - 3.5f };
			const float row{ static_cast<float>((i / 8) % 6) - 2.5f };
			for (const float depth : { 5.0f, 8.0f, 12.0f, 18.0f, 27.0f, 40.0f })
			{
				handles.push_back(meshes.AcquireMesh(resources[i], { binding }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ scale, scale, scale }, Quaternion::FromRotationY(0.7f * static_cast<float>(i) + depth),
					Vector3f{ column * 0.14f * depth, row * 0.18f * depth, depth })));
			}
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletCullViewParams poisonView{};
		for (float(&plane)[4] : poisonView.frustumPlanes)
		{
			plane[3] = 1.0e9f;
		}
		poisonView.cameraPos = CameraPositionFromWorldToView(worldToView);
		poisonView.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		poisonView.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
		poisonView.lodPixelThreshold = 0.0f;
		MeshletCullViewParams view{ poisonView };
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.lodPixelThreshold = 0.73f; // 既定の T(r.VisBuffer.LodPixelError。MeshletCookQuality.md §99)
		// SW のしきい値は既定(8 px)より大きくする: §99 の cook(段の誤差を max で積む)では既定の切り口が粗く、8 px では SW 担当が 100 個に届かない
		// (T 1.0 で 29 個・T 0.3 でも 76 個)。この検査は wave 詰めと矩形版の一致を見るもので、しきい値は SW 担当を十分に作るための値。
		view.swPixelThreshold = 16.0f;

		// wave 詰めとスキャンライン版(r.VisBuffer.SwRaster.Scanline)の両方を旧版(矩形版)と比べる。
		for (const SwVariant variant : { SwVariant::WavePack, SwVariant::Scanline })
		{
			const SwWavePackComparison r{ RunSwWavePackComparison(scene, viewProj, poisonView, view, kSize, false, variant) };
			ASSERT_GT(r.hwCount, 0u) << "前提: HW 担当がある";
			ASSERT_GT(r.live, r.hwCount + 100u) << "前提: SW 担当が 100 個以上";
			ASSERT_GT(r.swPixels, 1000u) << "前提: SW 担当のクラスタが描かれている";
			EXPECT_EQ(r.payloadMismatch, 0u) << "新しい版と旧版で payload が一致しない(variant " << static_cast<uint32_t>(variant) << ")";
			EXPECT_EQ(r.depthMismatch, 0u) << "新しい版と旧版で深度がビット一致しない(variant " << static_cast<uint32_t>(variant) << ")";
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		for (StaticMeshRenderResource& resource : resources)
		{
			resource.Destroy(*_device);
		}
	}

	/**
	* **二相オクルージョン(Phase B)が disocclusion を同フレームで復活させる**回帰網。
	* 前フレームにオクルーダが居た(= prev HZB はそれで奥を隠す)が、今フレームでオクルーダが消えた
	* (disocclusion)状況を作る。**Phase A(単相)は prev HZB のまま奥を消す**(1 フレーム遅延)。
	* **Phase B(二相)は相1 深度から今フレーム Hi-Z(hzb1)を作り直し、相2 で奥を復活させる**。
	* 1 グラフ完結: オクルーダのみ描画→prev HZB / Phase A=cull(prev HZB) / Phase B=cull1(prev HZB)→ラスタ→hzb1→cull2(hzb1)。
	*/
	TEST_F(MeshletVisBufferTest, TwoPhaseRevealsDisoccludedInstance)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferDisocclusionQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) }; // z=0.5・画面全体
		const Matrix44f behindTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f }) }; // z=4.5・中心

		// occlusion 判定用ビュー(奥だけを判定)。occlusionMinHzbTexels を下げて粗い mip 保守化を無効化。
		const auto makeCullView = [&](RGTextureHandle hzb, uint16_t levels)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = 0.0f;
			v.prevViewProj = viewProj; // 静止
			v.hzb = hzb;
			v.hzbWidth = HzbPass::HalfDimension(64);
			v.hzbHeight = HzbPass::HalfDimension(64);
			v.hzbMipCount = levels;
			v.occlusionEnabled = true;
			v.occlusionMinHzbTexels = 4;
			return v;
		};

		// 前フレーム相当のオクルーダのみのシーン(prev HZB を作るため)。今フレームはオクルーダが消える。
		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);

		MeshFeature meshes{ *_device };
		const MeshHandle back{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, behindTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		// prev HZB: オクルーダを occlusion 無しでラスタ → 深度 → HZB(= 前フレームにオクルーダが居た状態)。
		MeshletCullViewParams occView{};
		BuildMeshletFrustumPlanes(viewProj, occView.frustumPlanes);
		occView.cameraPos = CameraPositionFromWorldToView(worldToView);
		occView.viewForward = CameraForwardFromWorldToView(worldToView);
		{
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			occView.lodScale = 0.5f * 64.0f * m[5];
		}
		occView.lodPixelThreshold = 0.0f;
		const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, occView) };
		const VisBufferOutput occVis{ visBuffer.AddPass(graph, 64, 64, occScene, occCull, viewProj) };
		const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, 64, 64) };

		// Phase A(単相): 奥を prev HZB で判定 → 消える(disocclusion 遅延)。
		const MeshletCullOutputs cullA{ cull.AddPasses(graph, scene, makeCullView(prevHzb.texture, prevHzb.mipLevels)) };

		// Phase B: 相1(prev HZB)→ ラスタ(奥は消えるので空)→ hzb1(全 far)→ 相2(hzb1)→ 奥が復活。
		const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, makeCullView(prevHzb.texture, prevHzb.mipLevels)) };
		const VisBufferOutput vis1{ visBuffer.AddPass(graph, 64, 64, scene, cull1, viewProj) };
		const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, 64, 64) };
		const MeshletCullOutputs cull2{ cull.AddPasses(graph, scene, makeCullView(hzb1.texture, hzb1.mipLevels)) };

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 32,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"DisocclusionReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"DisocclusionReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = 32, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct DisoccData { RGBufferReadAccess a{}; RGBufferReadAccess b{}; };
		graph.AddComputePass<DisoccData>(u8"DisocclusionReadbackCopy",
			[&](ComputePassBuilder& builder, DisoccData& data)
			{
				data.a = builder.Read(cullA.counters, rhi::PipelineAccess::CopySrc);
				data.b = builder.Read(cull2.counters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const DisoccData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.a), 0, 16);
				ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.b), 0, 16);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		uint32_t counters[8]{};
		std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
		// Phase A(単相): prev HZB のオクルーダで奥が隠れたまま = 消える(1 フレーム遅延)。
		EXPECT_EQ(counters[0], 0u) << "Phase A: disocclusion 遅延で奥が消える(prev HZB のオクルーダのまま)";
		// Phase B(二相): 相1 で奥は消えるが、hzb1 は空(far)なので相2 で復活 = 同フレームで見える。
		EXPECT_EQ(counters[4], 1u) << "Phase B: 相2 が hzb1(空)で奥を復活させる(disocclusion を同フレーム解消)";

		meshes.ReleaseMesh(back);
		occMeshes.ReleaseMesh(occ);
		_device->DestroyBuffer(readback);
	}

	/**
	* **不変条件: オクルージョンカリングは絵(深度)を変えてはならない**。二相 render-once の最終深度が
	* 「オクルージョン完全 OFF」の深度と**バイト一致**することを、disocclusion シナリオ(前フレームは全面
	* オクルーダ・今フレームは消滅)+前フレーム別カメラ(reprojection 込み)で実 GPU 主張する。
	* 二相の経路(退避 → hzb1 → 復活 → **追記詰め**([n1,n1+n2))→ slotBase 付き追記ラスタ)を丸ごと通し、
	* 相2が実際に働いたこと(counters[byte12] = 復活数 > 0)も主張する(空振りの偽緑を防ぐ)。
	*/
	TEST_F(MeshletVisBufferGbvTest, TwoPhaseDepthMatchesNoOcclusion)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"TwoPhaseInvariantQuad");
		_uploads->Flush();

		// カメラ2つ: 前フレーム P0(横に 0.25 ずらす = prevViewProj が現フレームと異なる)・今フレーム P1。
		const auto makeViewProj = [](float cameraX)
		{
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi),
				Vector3f{ cameraX, 0.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
			return viewToClip * worldToView;
		};
		const Matrix44f viewProj0{ makeViewProj(0.25f) }; // 前フレーム
		const Matrix44f viewProj1{ makeViewProj(0.0f) };  // 今フレーム
		const Vector3f cameraPos1{ 0.0f, 0.0f, -2.0f };

		const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const Matrix44f behindTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 2.0f, 2.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f }) };

		// 前フレームのシーン = オクルーダのみ / 今フレームのシーン = 奥クアッドのみ(オクルーダ消滅)。
		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);

		MeshFeature meshes{ *_device };
		const MeshHandle back{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, behindTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		const auto makeView = [&](const Matrix44f& viewProj, RGTextureHandle hzb, uint16_t levels,
			const Matrix44f& prevViewProj)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = cameraPos1;
			v.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = 0.0f;
			v.prevViewProj = prevViewProj;
			if (hzb.IsValid())
			{
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(64);
				v.hzbHeight = HzbPass::HalfDimension(64);
				v.hzbMipCount = levels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 4;
			}
			return v;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass raster{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		// ---- 前フレーム(P0): オクルーダを描いて prev HZB を生成。 ----
		const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene,
			makeView(viewProj0, RGTextureHandle{}, 0, viewProj0)) };
		const VisBufferOutput occVis{ raster.AddPass(graph, 64, 64, occScene, occCull, viewProj0) };
		const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, 64, 64) };

		// ---- (a) リファレンス: 今フレーム(P1)・オクルージョン OFF。 ----
		const MeshletCullOutputs refCull{ cull.AddPasses(graph, scene,
			makeView(viewProj1, RGTextureHandle{}, 0, viewProj1)) };
		const VisBufferOutput refVis{ raster.AddPass(graph, 64, 64, scene, refCull, viewProj1) };

		// ---- (b) 二相: 相1(prev HZB × 前フレーム行列)→ hzb1 → 相2(復活+追記詰め)→ 追記ラスタ。 ----
		MeshletCullViewParams phase1View{ makeView(viewProj1, prevHzb.texture, prevHzb.mipLevels, viewProj0) };
		phase1View.twoPhaseDeferred = true;
		const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
		const VisBufferOutput vis1{ raster.AddPass(graph, 64, 64, scene, cull1, viewProj1) };
		const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, 64, 64) };
		const MeshletCullViewParams hzb1View{ makeView(viewProj1, hzb1.texture, hzb1.mipLevels, viewProj1) };
		const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1, hzb1View) };
		ASSERT_TRUE(deferredOut.meshDispatchArgs.IsValid());
		(void)raster.AddAppendPass(graph, scene, cull1.visibleList, deferredOut.meshDispatchArgs, cull1.counters,
			capacity, vis1, viewProj1);

		// ---- readback: 深度2枚(64x64 D32 = 行 256B ぴったり)+ counters(16B)。 ----
		constexpr uint64_t kDepthBytes{ 64ull * 256 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kDepthBytes * 2 + 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"TwoPhaseInvariantReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"TwoPhaseInvariantReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kDepthBytes * 2 + 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGTextureSRV refDepth{};
			RGTextureSRV twoPhaseDepth{};
			RGBufferReadAccess counters{};
		};
		graph.AddComputePass<CopyData>(u8"TwoPhaseInvariantCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.refDepth = builder.Read(graph.CreateSRV(refVis.depth), rhi::PipelineAccess::CopySrc);
				data.twoPhaseDepth = builder.Read(graph.CreateSRV(vis1.depth), rhi::PipelineAccess::CopySrc);
				data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, refTex = refVis.depth, twoPhaseTex = vis1.depth](
				const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(refTex), 0, 0);
				ctx.CopyTextureToBuffer(readback, kDepthBytes, registry.GetTexture(twoPhaseTex), 0, 0);
				ctx.CopyBuffer(readback, kDepthBytes * 2, registry.GetBuffer(data.counters), 0, 16);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* refDepth{ reinterpret_cast<const float*>(bytes) };
		uint32_t nonFar{ 0 };
		for (uint32_t i = 0; i < 64 * 64; ++i)
		{
			if (refDepth[i] != 0.0f) { ++nonFar; }
		}
		EXPECT_GT(nonFar, 32u) << "リファレンス深度に幾何が無い(テストシーンが不成立 = 空振り)";

		const auto* counters{ reinterpret_cast<const uint32_t*>(bytes + kDepthBytes * 2) };
		EXPECT_GT(counters[3], 0u) << "相2 の復活数(counters[byte12])が 0 = 二相経路を通っていない(空振り)";

		EXPECT_EQ(0, std::memcmp(bytes, bytes + kDepthBytes, kDepthBytes))
			<< "二相オクルージョンの最終深度がオクルージョン OFF と不一致(over-cull または二重描画)";

		meshes.ReleaseMesh(back);
		occMeshes.ReleaseMesh(occ);
		_device->DestroyBuffer(readback);
	}

	/**
	* **静止カメラで数フレーム回しても、オクルージョンは絵(深度)を変えない**(粗い mip の保守化 = MinHzbTexels を
	* 最小の 1 にして)。単相は前フレームの Hi-Z だけで判定するので、判定が 1 度でも過剰に落とすと、落ちたものが
	* 深度に書かれず次フレームの Hi-Z からも欠け、そのまま消え続ける(フィードバック)。2 冪でない横長の解像度
	* (Hi-Z の端の列・行の扱いが効く)で、単相・二相とも**全フレーム**の深度がオクルージョン OFF とバイト一致する
	* ことを主張する(途中で消えて後で復活する不具合も落とす)。次フレームへ渡す Hi-Z は本番(GBufferNode)と同じ:
	* 単相 = 最終深度、二相 = 相1 の深度から作った hzb1(相2 の復活分は次フレームの遮蔽物に入らない)。
	* 単相で実際に隠れたインスタンスが落ちていること(空振りでないこと)も確かめる。
	* 検出力: IsOccludedByHzb の走査で範囲の最後の行・列を読まない変異で落ちる(2026-10-01 確認)。
	*/
	void MeshletVisBufferTest::RunStaticCameraOcclusionConvergence(const uint32_t probeBits, const bool vertexRefine, uint32_t* const survivors,
		uint32_t* const phase2Revived, const bool ortho, const bool clusterBox, const bool stripBoxes)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		if (stripBoxes)
		{
			meshData.meshletBoxes.clear(); // 古い cook と同じ(箱の区画なし = ヘッダの bit1 なし)
		}
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"OcclusionConvergeQuad");
		_uploads->Flush();

		constexpr uint32_t kWidth{ 320 };  // 2 冪でない(Hi-Z は 256×128 へ切り上げ半分)。行 1280 B = 256 B の倍数
		constexpr uint32_t kHeight{ 136 };
		constexpr uint32_t kFrames{ 4 };
		const float aspect{ static_cast<float>(kWidth) / static_cast<float>(kHeight) };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		// 正射影: 縦 ±3.75・横 ±8.82(透視の奥 z = 4.5 の可視範囲とほぼ同じ)。
		constexpr float kOrthoHalfHeight{ 3.75f };
		const Matrix44f viewToClip{ ortho
			? Matrix44f::OrthographicReverseRh(kOrthoHalfHeight * aspect, kOrthoHalfHeight, 0.1f, 100.0f)
			: Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, aspect, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		// 中央のオクルーダ(world z=0.5)・その後ろに完全に隠れる小クアッド・画面の端(一部は画面外へはみ出す)と
		// オクルーダの縁をまたぐ見えるクアッド(world z=4.5)。
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const auto add = [&](const float x, const float y, const float z, const float sx, const float sy)
		{
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ sx, sy, 1.0f }, Quaternion::Identity, Vector3f{ x, y, z })));
		};
		// オクルーダは画面の約 74%×69%(world z=0.5 の可視範囲は ±3.39×±1.44)。奥(z=4.5)へ投影すると ±6.5×±2.6 を隠す。
		// 正射影は陰が平行なので、同じ ±6.5×±2.6 を隠す大きさにする。
		if (ortho)
		{
			add(0.0f, 0.0f, 0.0f, 13.0f, 5.2f);
		}
		else
		{
			add(0.0f, 0.0f, 0.0f, 5.0f, 2.0f);
		}
		uint32_t hiddenCount{ 0 };
		for (int32_t ix = -2; ix <= 2; ++ix)
		{
			for (int32_t iy = -1; iy <= 1; ++iy)
			{
				add(static_cast<float>(ix) * 1.2f, static_cast<float>(iy) * 0.8f, 4.0f, 0.5f, 0.5f);
				++hiddenCount;
			}
		}
		// 奥の可視範囲は ±8.8×±3.75。左右の帯(一部は画面外へはみ出す)・上下の帯・オクルーダの縁をまたぐもの。
		for (const float x : { -8.6f, -7.5f, 7.5f, 8.6f })
		{
			for (const float y : { -3.3f, 0.0f, 3.3f })
			{
				add(x, y, 4.0f, 0.8f, 0.8f);
			}
		}
		for (const float x : { -4.0f, 0.0f, 4.0f })
		{
			add(x, -3.3f, 4.0f, 0.8f, 0.8f);
			add(x, 3.3f, 4.0f, 0.8f, 0.8f);
		}
		add(-6.5f, 0.0f, 4.0f, 1.0f, 1.0f);
		add(6.5f, 0.0f, 4.0f, 1.0f, 1.0f);
		add(0.0f, 2.6f, 4.0f, 1.0f, 1.0f);
		add(0.0f, -2.6f, 4.0f, 1.0f, 1.0f);
		// オクルーダのすぐ後ろ(z = 0.3)の隠れた小クアッド: 球の最近点(中心 − 半径)はオクルーダより手前なので球では落ちず、
		// 頂点(全部 z = 0.3)の矩形なら落ちる(r.VisBuffer.Occlusion.VertexRefine の効きの確かめ。MeshletCookQuality.md §31)。
		add(0.5f, 0.2f, 0.3f, 0.6f, 0.6f);
		// 正射影: オクルーダの左右の縁(x = ±6.5)の内側に隠れた小クアッド(奥 z = 4.0。中心を縁から 0.4〜2.2 内側へずらして並べる)。
		// 従来の mip(矩形が 1 辺 1〜2 テクセルに収まる粗い mip)では矩形のテクセルがオクルーダの外へかかって 1 つも落ちず、
		// 1 辺 4 テクセルの細かい mip(r.VisBuffer.Occlusion.ProbeTexels 4)なら一部が落ちる(2026-10-15 の実測: 生存 44 → 36。
		// MeshletCookQuality.md §31)。インスタンス単位の判定は従来の mip のままなので、hiddenCount(インスタンスで落ちる数)には数えない。
		if (ortho)
		{
			const float ys[10]{ -2.2f, -1.71f, -1.22f, -0.73f, -0.24f, 0.24f, 0.73f, 1.22f, 1.71f, 2.2f };
			for (int32_t k = 0; k < 10; ++k)
			{
				add(6.1f - 0.2f * static_cast<float>(k), ys[k], 3.5f, 0.5f, 0.5f);
				add(-6.1f + 0.2f * static_cast<float>(k), ys[k], 3.5f, 0.5f, 0.5f);
			}
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);
		const uint32_t instanceCount{ static_cast<uint32_t>(handles.size()) };

		const auto makeView = [&](RGTextureHandle hzb, uint16_t levels)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * static_cast<float>(kHeight) * m[5];
			v.lodPixelThreshold = 0.0f;
			v.prevViewProj = viewProj; // 静止
			v.orthoLod = ortho; // 正射影のメインビュー(GBufferNode と同じ = IsOrthographicProjection で orthoLod・視線 = カメラの前)
			v.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			if (hzb.IsValid())
			{
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(kWidth);
				v.hzbHeight = HzbPass::HalfDimension(kHeight);
				v.hzbMipCount = levels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 1u | probeBits; // 粗い mip の保守化なし(最も積極的)+ 矩形の bit(上位 bit)
				v.occlusionVertexRefine = vertexRefine;
				v.occlusionClusterBox = clusterBox;
			}
			return v;
		};

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass raster{ *_device, *_shaders, *_psoCache };
		std::vector<std::unique_ptr<HzbPass>> hzbPasses{};
		const auto buildHzb = [&](RenderGraph& graph, RGTextureHandle depth)
		{
			hzbPasses.push_back(std::make_unique<HzbPass>(*_device, *_shaders, *_psoCache));
			return hzbPasses.back()->AddPass(graph, depth, kWidth, kHeight);
		};
		RenderGraph graph{ *_device, *_pool };

		// リファレンス: オクルージョン OFF。
		const MeshletCullOutputs refCull{ cull.AddPasses(graph, scene, makeView(RGTextureHandle{}, 0)) };
		const VisBufferOutput refVis{ raster.AddPass(graph, kWidth, kHeight, scene, refCull, viewProj) };

		// 単相: フレーム 0 は Hi-Z 無し(起動直後)、以後は前フレームの最終深度の Hi-Z で判定する。
		std::vector<RGTextureHandle> frameDepths{}; // [単相 0..kFrames) [二相 0..kFrames)
		MeshletCullOutputs singleCull{};
		{
			HzbResult prevHzb{};
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				singleCull = cull.AddPasses(graph, scene, makeView(prevHzb.texture, prevHzb.mipLevels));
				const VisBufferOutput vis{ raster.AddPass(graph, kWidth, kHeight, scene, singleCull, viewProj) };
				prevHzb = buildHzb(graph, vis.depth);
				frameDepths.push_back(vis.depth);
			}
		}

		// 二相: 相1(前フレームの Hi-Z)→ hzb1 → 相2(復活 + 追記)。次フレームへは hzb1 を渡す(本番と同じ)。
		RGBufferHandle twoPhaseCounters{}; // 最終フレームの相1 の counters([byte12] = 相2 の復活数)
		{
			HzbResult prevHzb{};
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				VisBufferOutput vis{};
				if (!prevHzb.texture.IsValid())
				{
					const MeshletCullOutputs c{ cull.AddPasses(graph, scene, makeView(RGTextureHandle{}, 0)) };
					vis = raster.AddPass(graph, kWidth, kHeight, scene, c, viewProj);
					prevHzb = buildHzb(graph, vis.depth);
				}
				else
				{
					MeshletCullViewParams phase1View{ makeView(prevHzb.texture, prevHzb.mipLevels) };
					phase1View.twoPhaseDeferred = true;
					const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
					vis = raster.AddPass(graph, kWidth, kHeight, scene, cull1, viewProj);
					const HzbResult hzb1{ buildHzb(graph, vis.depth) };
					const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(
						graph, scene, cull1, makeView(hzb1.texture, hzb1.mipLevels)) };
					ASSERT_TRUE(deferredOut.meshDispatchArgs.IsValid());
					(void)raster.AddAppendPass(graph, scene, cull1.visibleList, deferredOut.meshDispatchArgs,
						cull1.counters, capacity, vis, viewProj);
					prevHzb = hzb1;
					twoPhaseCounters = cull1.counters;
				}
				frameDepths.push_back(vis.depth);
			}
		}

		constexpr uint64_t kDepthBytes{ static_cast<uint64_t>(kWidth) * 4 * kHeight };
		const uint64_t depthCount{ 1 + frameDepths.size() };
		const uint64_t readbackBytes{ kDepthBytes * depthCount + 32 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"OcclusionConvergeReadback" }) };
		ASSERT_TRUE(twoPhaseCounters.IsValid());
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OcclusionConvergeReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = readbackBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		// Execute のキャプチャは破棄が自明な型だけ = 固定長配列で渡す。
		std::array<RGTextureHandle, 1 + 2 * kFrames> copyDepths{};
		ASSERT_EQ(frameDepths.size() + 1, copyDepths.size());
		copyDepths[0] = refVis.depth;
		std::copy(frameDepths.begin(), frameDepths.end(), copyDepths.begin() + 1);
		struct CopyData
		{
			RGBufferReadAccess counters{};
			RGBufferReadAccess twoPhaseCounters{};
		};
		graph.AddComputePass<CopyData>(u8"OcclusionConvergeCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (const RGTextureHandle depth : copyDepths)
				{
					(void)builder.Read(graph.CreateSRV(depth), rhi::PipelineAccess::CopySrc);
				}
				data.counters = builder.Read(singleCull.counters, rhi::PipelineAccess::CopySrc);
				data.twoPhaseCounters = builder.Read(twoPhaseCounters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, copyDepths](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				for (size_t i = 0; i < copyDepths.size(); ++i)
				{
					ctx.CopyTextureToBuffer(readback, kDepthBytes * i, registry.GetTexture(copyDepths[i]), 0, 0);
				}
				ctx.CopyBuffer(readback, kDepthBytes * copyDepths.size(), registry.GetBuffer(data.counters), 0, 16);
				ctx.CopyBuffer(readback, kDepthBytes * copyDepths.size() + 16, registry.GetBuffer(data.twoPhaseCounters), 0, 16);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* refDepth{ reinterpret_cast<const float*>(bytes) };
		uint32_t nonFar{ 0 };
		for (uint32_t i = 0; i < kWidth * kHeight; ++i)
		{
			if (refDepth[i] != 0.0f) { ++nonFar; }
		}
		EXPECT_GT(nonFar, kWidth * kHeight / 8) << "リファレンス深度に幾何が無い(テストシーンが不成立 = 空振り)";

		const auto* counters{ reinterpret_cast<const uint32_t*>(bytes + kDepthBytes * depthCount) };
		EXPECT_LE(counters[0] + hiddenCount, instanceCount)
			<< "単相の最終フレームで隠れたインスタンスが落ちていない(オクルージョンが効いていない = 空振り)。可視 "
			<< counters[0] << " / 全 " << instanceCount;
		EXPECT_GT(counters[0], 0u);
		if (survivors != nullptr)
		{
			*survivors = counters[2]; // [byte8] = 生存クラスタ数(詰め後)
		}
		if (phase2Revived != nullptr)
		{
			*phase2Revived = counters[4 + 3]; // 二相の最終フレームの [byte12] = 相2 の復活クラスタ数
		}

		const auto countDiff = [&](const uint8_t* depth)
		{
			const auto* a{ reinterpret_cast<const float*>(depth) };
			uint32_t diff{ 0 };
			for (uint32_t i = 0; i < kWidth * kHeight; ++i)
			{
				if (a[i] != refDepth[i]) { ++diff; }
			}
			return diff;
		};
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			EXPECT_EQ(countDiff(bytes + kDepthBytes * (1 + frame)), 0u)
				<< "単相 フレーム " << frame << " の深度がオクルージョン OFF と不一致(過剰カリング)";
			EXPECT_EQ(countDiff(bytes + kDepthBytes * (1 + kFrames + frame)), 0u)
				<< "二相 フレーム " << frame << " の深度がオクルージョン OFF と不一致(過剰カリング)";
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
	}

	TEST_F(MeshletVisBufferTest, StaticCameraOcclusionConvergesToNoOcclusionAtFinestThreshold)
	{
		RunStaticCameraOcclusionConvergence(0u);
	}

	// 同じ主張を、遮蔽の判定の矩形の 2 つの bit(主ビューの既定。画面にかかる部分だけで判定 + 球の厳密な矩形。r.VisBuffer.Occlusion.ClampToScreen /
	// ExactSphere。MeshletCookQuality.md §28)を両方立てて確かめる。シーンには画面の端からはみ出すクアッドがある(ClampToScreen の対象)。
	TEST_F(MeshletVisBufferTest, StaticCameraOcclusionWithScreenClampAndExactSphereConverges)
	{
		RunStaticCameraOcclusionConvergence(0x80000000u | 0x40000000u);
	}

	// 同じ主張を、遮蔽の判定の opt-in 2 つ(MeshletCookQuality.md §31)を立てて確かめる:
	// 頂点の矩形の判定(r.VisBuffer.Occlusion.VertexRefine)+ 読むテクセルの 1 辺 16(r.VisBuffer.Occlusion.ProbeTexels。bit 24..29)。
	// 深度は全フレームで遮蔽なしとバイト一致し、単相の最終フレームの生存クラスタは opt-in なし(既定の 2 bit だけ)より少ない
	// (オクルーダのすぐ後ろの小クアッドは球では落ちず頂点の矩形で落ちる = 空振りでない)。
	// 二相の静止の最終フレームでは相2 が何も復活させない(相2 も頂点の矩形で判定し直す。相2 が球だけなら、相1 が頂点の矩形で退避した
	// 小クアッドを毎フレーム復活させる)。
	TEST_F(MeshletVisBufferTest, StaticCameraOcclusionWithVertexRefineAndProbeTexelsConverges)
	{
		constexpr uint32_t kDefaultBits{ 0x80000000u | 0x40000000u };
		uint32_t baseline{ 0 };
		uint32_t baselineRevived{ 0xFFFFFFFFu };
		RunStaticCameraOcclusionConvergence(kDefaultBits, false, &baseline, &baselineRevived);
		uint32_t refined{ 0 };
		uint32_t refinedRevived{ 0xFFFFFFFFu };
		RunStaticCameraOcclusionConvergence(kDefaultBits | (16u << 24), true, &refined, &refinedRevived);
		EXPECT_GT(baseline, 0u);
		EXPECT_GT(refined, 0u);
		EXPECT_LT(refined, baseline) << "頂点の矩形の判定が球で落ちないクラスタを落としていない(空振り)";
		EXPECT_EQ(baselineRevived, 0u) << "静止の二相で相2 が復活させた(既定)";
		EXPECT_EQ(refinedRevived, 0u) << "静止の二相で相2 が復活させた(相2 が頂点の矩形で判定し直していない)";
	}

	// 主ビューの既定の組み合わせ(画面の中の部分 + 球の厳密な矩形 + 読むテクセルの 1 辺 4 = r.VisBuffer.Occlusion.ProbeTexels の既定)で、
	// 静止カメラの単相・二相の全フレームの深度が遮蔽なしとバイト一致し、二相の相2 が何も復活させない。
	TEST_F(MeshletVisBufferTest, StaticCameraOcclusionWithDefaultProbeTexelsConverges)
	{
		uint32_t revived{ 0xFFFFFFFFu };
		RunStaticCameraOcclusionConvergence(0x80000000u | 0x40000000u | (4u << 24), false, nullptr, &revived);
		EXPECT_EQ(revived, 0u) << "静止の二相で相2 が復活させた";
	}

	// 正射影のメインビューでも読むテクセルの 1 辺の上限(ProbeTexels 4)が効く(IsOccludedByRefinement が ComputeHzbProbeOrthoReverseZ で
	// 判定し直す。影のビューには効かない)。深度は全フレームで遮蔽なしとバイト一致し、単相の最終フレームの生存クラスタは bit なしより
	// 少ない(オクルーダの縁のすぐ内側の小クアッドが細かい mip で落ちる = 空振りでない)。二相の静止では相2 が何も復活させない。
	TEST_F(MeshletVisBufferTest, OrthoStaticCameraOcclusionWithProbeTexelsConverges)
	{
		constexpr uint32_t kDefaultBits{ 0x80000000u | 0x40000000u };
		uint32_t baseline{ 0 };
		uint32_t baselineRevived{ 0xFFFFFFFFu };
		RunStaticCameraOcclusionConvergence(kDefaultBits, false, &baseline, &baselineRevived, true);
		uint32_t refined{ 0 };
		uint32_t refinedRevived{ 0xFFFFFFFFu };
		RunStaticCameraOcclusionConvergence(kDefaultBits | (4u << 24), false, &refined, &refinedRevived, true);
		EXPECT_GT(refined, 0u);
		EXPECT_LT(refined, baseline) << "正射影で細かい mip の判定が従来の mip で落ちないクラスタを落としていない(空振り)";
		EXPECT_EQ(baselineRevived, 0u) << "静止の二相で相2 が復活させた(bit なし)";
		EXPECT_EQ(refinedRevived, 0u) << "静止の二相で相2 が復活させた(相2 が細かい mip で判定し直していない)";
	}

	/**
	* **ClampToScreen の安全性は二相の相2 が支える**ことの確かめ(MeshletCookQuality.md §28)。
	* フレーム 0: 画面の左の縁にかかるクアッド(奥 z = 4.5)の、画面の中の部分だけが手前のオクルーダに隠れている。
	* フレーム 1: カメラが左へ動き、そのクアッドが全部見える(前フレームの画面の外だった部分も、オクルーダの外へ出る)。
	* ClampToScreen では相1(前フレームの Hi-Z)がそのクアッドを落とし(相1 だけの深度は遮蔽なしと違う = 空振りでない)、
	* 相2(今フレームの Hi-Z)が拾い直して、最終の深度は遮蔽なしとバイト一致する。bit なし(従来)は相1 で判定しない(reason 4)ので
	* 相1 だけでも一致する。相2 の復活を外す変異で最後の主張が落ちる。
	* ortho = true は同じ主張を正射影のメインビュー(エディタの上・横の視点。HZB は ComputeHzbProbeOrthoReverseZ。ExactSphere の
	* bit は透視の式なので使われず、8 隅の矩形のまま)で確かめる。正射影はオクルーダの陰が平行なので、オクルーダは対象の
	* 画面の外の部分(奥の x < -9.2)を隠さない大きさにする。
	*/
	void MeshletVisBufferTest::RunTwoPhaseRescueOnPan(const bool ortho, const bool vertexRefine, const uint32_t probeTexels, const bool clusterBox)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"OcclusionPanQuad");
		_uploads->Flush();

		constexpr uint32_t kWidth{ 320 };
		constexpr uint32_t kHeight{ 136 };
		// kHzbProbeClampToScreen | kHzbProbeExactSphere | 読むテクセルの 1 辺の上限(kHzbProbeSpanShift = 24)
		const uint32_t kProbeBits{ 0x80000000u | 0x40000000u | (probeTexels << 24) };
		const float aspect{ static_cast<float>(kWidth) / static_cast<float>(kHeight) };
		// 正射影: 縦 ±3.8・横 ±8.94(奥でも手前でも同じ)。カメラ x = 0 で画面の横の範囲は ±8.94、x = -1.5 で [-10.44, 7.44]。
		constexpr float kOrthoHalfHeight{ 3.8f };
		const Matrix44f viewToClip{ ortho
			? Matrix44f::OrthographicReverseRh(kOrthoHalfHeight * aspect, kOrthoHalfHeight, 0.1f, 100.0f)
			: Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, aspect, 0.1f) };
		const auto worldToViewAt = [&](const float cameraX)
		{
			return Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ cameraX, 0.0f, -2.0f }).InverseFast();
		};
		const Matrix44f worldToView0{ worldToViewAt(0.0f) };
		const Matrix44f worldToView1{ worldToViewAt(-1.5f) };
		const Matrix44f viewProj0{ viewToClip * worldToView0 };
		const Matrix44f viewProj1{ viewToClip * worldToView1 };

		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const auto add = [&](const float x, const float y, const float z, const float sx, const float sy)
		{
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ sx, sy, 1.0f }, Quaternion::Identity, Vector3f{ x, y, z })));
		};
		// オクルーダ(world z = 0.5・x ∈ [-4, 0]・y ∈ [-1.5, 1.5])。カメラ x = 0 から奥(z = 4.5)へ投影すると x ∈ [-10.4, 0]、
		// カメラ x = -1.5 からは x ∈ [-8.0, 2.4] を隠す。奥の画面の横の範囲は x = 0 で ±8.8、x = -1.5 で [-10.3, 7.3]。
		// 正射影のオクルーダ(world z = 0.5・x ∈ [-9.2, -4]・y ∈ [-2, 2])は、フレーム 0 の画面の中の対象(x ∈ [-8.94, -8.5])と
		// その球の矩形(x ∈ [-8.94, -8.29]・y ∈ ±0.71)を隠し、対象の x ∈ [-9.5, -9.2] は隠さない(フレーム 1 で見える)。
		if (ortho)
		{
			add(-6.6f, 0.0f, 0.0f, 5.2f, 4.0f);
		}
		else
		{
			add(-2.0f, 0.0f, 0.0f, 4.0f, 3.0f);
		}
		// 対象: 奥の x ∈ [-9.5, -8.5]。フレーム 0 は左の縁(透視 -8.8・正射影 -8.94)をまたぎ、画面の中の部分はオクルーダの陰。
		// フレーム 1 は全部見える(正射影はオクルーダの外の x ∈ [-9.5, -9.2] が見える)。
		add(-9.0f, 0.0f, 4.0f, 1.0f, 1.0f);
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		const auto makeView = [&](const Matrix44f& viewProj, const Matrix44f& worldToView, const Matrix44f& prevViewProj,
			RGTextureHandle hzb, const uint16_t levels, const uint32_t probeBits)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * static_cast<float>(kHeight) * m[5];
			v.lodPixelThreshold = 0.0f;
			v.prevViewProj = prevViewProj;
			// 正射影のメインビュー(GBufferNode と同じ = IsOrthographicProjection で orthoLod・視線 = カメラの前)。
			v.orthoLod = ortho;
			v.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			if (hzb.IsValid())
			{
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(kWidth);
				v.hzbHeight = HzbPass::HalfDimension(kHeight);
				v.hzbMipCount = levels;
				v.occlusionEnabled = true;
				v.occlusionMinHzbTexels = 1u | probeBits;
				v.occlusionVertexRefine = vertexRefine && probeBits != 0u; // bit なし(従来)の相1 は従来の判定のまま比べる
				v.occlusionClusterBox = clusterBox && probeBits != 0u;
			}
			return v;
		};
		ASSERT_EQ(IsOrthographicProjection(viewToClip), ortho);

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass raster{ *_device, *_shaders, *_psoCache };
		std::vector<std::unique_ptr<HzbPass>> hzbPasses{};
		const auto buildHzb = [&](RenderGraph& graph, RGTextureHandle depth)
		{
			hzbPasses.push_back(std::make_unique<HzbPass>(*_device, *_shaders, *_psoCache));
			return hzbPasses.back()->AddPass(graph, depth, kWidth, kHeight);
		};
		RenderGraph graph{ *_device, *_pool };

		// フレーム 0(遮蔽なし)→ 前フレームの Hi-Z。フレーム 1 の遮蔽なし = 参照。
		const MeshletCullOutputs cull0{ cull.AddPasses(graph, scene, makeView(viewProj0, worldToView0, viewProj0, RGTextureHandle{}, 0, 0u)) };
		const VisBufferOutput vis0{ raster.AddPass(graph, kWidth, kHeight, scene, cull0, viewProj0) };
		const HzbResult hzb0{ buildHzb(graph, vis0.depth) };
		const MeshletCullOutputs refCull{ cull.AddPasses(graph, scene, makeView(viewProj1, worldToView1, viewProj1, RGTextureHandle{}, 0, 0u)) };
		const VisBufferOutput refVis{ raster.AddPass(graph, kWidth, kHeight, scene, refCull, viewProj1) };

		// フレーム 1: 相1 だけ(bit あり / なし)と、二相の最終(bit あり)。
		const auto phase1Only = [&](const uint32_t bits)
		{
			const MeshletCullOutputs c{ cull.AddPasses(graph, scene,
				makeView(viewProj1, worldToView1, viewProj0, hzb0.texture, hzb0.mipLevels, bits)) };
			return raster.AddPass(graph, kWidth, kHeight, scene, c, viewProj1);
		};
		const VisBufferOutput phase1Clamp{ phase1Only(kProbeBits) };
		const VisBufferOutput phase1Plain{ phase1Only(0u) };
		VisBufferOutput twoPhase{};
		{
			MeshletCullViewParams v{ makeView(viewProj1, worldToView1, viewProj0, hzb0.texture, hzb0.mipLevels, kProbeBits) };
			v.twoPhaseDeferred = true;
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, v) };
			twoPhase = raster.AddPass(graph, kWidth, kHeight, scene, cull1, viewProj1);
			const HzbResult hzb1{ buildHzb(graph, twoPhase.depth) };
			const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1,
				makeView(viewProj1, worldToView1, viewProj1, hzb1.texture, hzb1.mipLevels, kProbeBits)) };
			ASSERT_TRUE(deferredOut.meshDispatchArgs.IsValid());
			(void)raster.AddAppendPass(graph, scene, cull1.visibleList, deferredOut.meshDispatchArgs, cull1.counters, capacity, twoPhase, viewProj1);
		}

		constexpr uint64_t kDepthBytes{ static_cast<uint64_t>(kWidth) * 4 * kHeight };
		const std::array<RGTextureHandle, 4> copyDepths{ refVis.depth, phase1Clamp.depth, phase1Plain.depth, twoPhase.depth };
		const uint64_t readbackBytes{ kDepthBytes * copyDepths.size() };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OcclusionPanReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OcclusionPanReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			uint32_t unused{ 0 };
		};
		graph.AddComputePass<CopyData>(u8"OcclusionPanCopy",
			[&](ComputePassBuilder& builder, CopyData&)
			{
				for (const RGTextureHandle depth : copyDepths)
				{
					(void)builder.Read(graph.CreateSRV(depth), rhi::PipelineAccess::CopySrc);
				}
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, copyDepths](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				for (size_t i = 0; i < copyDepths.size(); ++i)
				{
					ctx.CopyTextureToBuffer(readback, kDepthBytes * i, registry.GetTexture(copyDepths[i]), 0, 0);
				}
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto depthAt = [&](const size_t index) { return reinterpret_cast<const float*>(bytes + kDepthBytes * index); };
		const auto countDiff = [&](const size_t index)
		{
			uint32_t diff{ 0 };
			for (uint32_t i = 0; i < kWidth * kHeight; ++i)
			{
				if (depthAt(index)[i] != depthAt(0)[i]) { ++diff; }
			}
			return diff;
		};
		uint32_t covered{ 0 };
		for (uint32_t i = 0; i < kWidth * kHeight; ++i)
		{
			if (depthAt(0)[i] != 0.0f) { ++covered; }
		}
		EXPECT_GT(covered, 0u) << "参照の深度に幾何が無い(シーンが不成立)";
		EXPECT_GT(countDiff(1), 0u) << "ClampToScreen の相1 が対象を落としていない(この主張の空振り)";
		EXPECT_EQ(countDiff(2), 0u) << "bit なし(従来)の相1 が対象を落とした(画面からはみ出す物は判定しないはず)";
		EXPECT_EQ(countDiff(3), 0u) << "二相の最終の深度が遮蔽なしと不一致(相2 が拾い直していない)";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(readback);
	}

	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenCameraPans)
	{
		RunTwoPhaseRescueOnPan(false);
	}

	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenOrthoCameraPans)
	{
		RunTwoPhaseRescueOnPan(true);
	}

	// 同じ主張を主ビューの既定の読むテクセルの 1 辺 4(r.VisBuffer.Occlusion.ProbeTexels 4。MeshletCookQuality.md §31)で、透視と正射影の両方。
	// 相1 も相2 も細かい mip で判定し直すが、相2 は今フレームの Hi-Z で判定するので、相1 が落とした見える物を拾い直す。
	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithProbeTexels)
	{
		RunTwoPhaseRescueOnPan(false, false, 4u);
	}

	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenOrthoCameraPansWithProbeTexels)
	{
		RunTwoPhaseRescueOnPan(true, false, 4u);
	}

	// 同じ主張を頂点の矩形の判定(r.VisBuffer.Occlusion.VertexRefine。MeshletCookQuality.md §31)を立てて: 相2 も頂点の矩形で判定し直すが、
	// 今フレームの変換と Hi-Z で判定するので、相1 が落とした見える物を拾い直す。
	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithVertexRefine)
	{
		RunTwoPhaseRescueOnPan(false, true);
	}

	// クラスタの箱の判定(r.VisBuffer.Occlusion.ClusterBox。RenderPipeline.md §2-1-h)を主ビューの既定の組み合わせ(画面の中の部分 + 球の厳密な矩形 +
	// ProbeTexels 4)に足して、静止カメラの単相・二相の全フレームの深度が遮蔽なしとバイト一致し、単相の最終フレームの生存クラスタは箱なしより
	// 少なく(オクルーダのすぐ後ろの小クアッドは球では落ちず、平らな箱なら落ちる = 空振りでない)、二相の静止では相2 が何も復活させない
	// (相2 も箱で判定し直す)。箱を持たないメッシュ(古い cook)では ClusterBox を立てても既定と同じ数(球だけ)。透視と正射影。
	TEST_F(MeshletVisBufferTest, StaticCameraOcclusionWithClusterBoxConverges)
	{
		constexpr uint32_t kDefaultBits{ 0x80000000u | 0x40000000u | (4u << 24) };
		for (const bool ortho : { false, true })
		{
			uint32_t baseline{ 0 };
			uint32_t baselineRevived{ 0xFFFFFFFFu };
			RunStaticCameraOcclusionConvergence(kDefaultBits, false, &baseline, &baselineRevived, ortho);
			uint32_t boxed{ 0 };
			uint32_t boxedRevived{ 0xFFFFFFFFu };
			RunStaticCameraOcclusionConvergence(kDefaultBits, false, &boxed, &boxedRevived, ortho, true);
			uint32_t stripped{ 0 };
			uint32_t strippedRevived{ 0xFFFFFFFFu };
			RunStaticCameraOcclusionConvergence(kDefaultBits, false, &stripped, &strippedRevived, ortho, true, true);
			EXPECT_GT(boxed, 0u) << (ortho ? "正射影" : "透視");
			EXPECT_LT(boxed, baseline) << (ortho ? "正射影" : "透視") << ": 箱の判定が球で落ちないクラスタを落としていない(空振り)";
			EXPECT_EQ(stripped, baseline) << (ortho ? "正射影" : "透視") << ": 箱を持たないメッシュで結果が変わった(球だけのはず)";
			EXPECT_EQ(baselineRevived, 0u);
			EXPECT_EQ(boxedRevived, 0u) << (ortho ? "正射影" : "透視") << ": 静止の二相で相2 が復活させた(相2 が箱で判定し直していない)";
			EXPECT_EQ(strippedRevived, 0u);
		}
	}

	// カメラが動いたとき、箱の判定を立てても相2 が相1 の落とした見える物を拾い直す(透視・正射影)。
	TEST_F(MeshletVisBufferTest, TwoPhaseRescuesScreenClampedClusterWhenCameraPansWithClusterBox)
	{
		RunTwoPhaseRescueOnPan(false, false, 4u, true);
		RunTwoPhaseRescueOnPan(true, false, 4u, true);
	}

	/**
	* シャドウ meshlet 化の一気通貫:**ortho ライトビュー(標準 Z)のカリング(orthoLod=テクセル基準 LOD・
	* コーン無効)→ depth-only メッシュシェーダラスタ**が期待深度を書くことを実 GPU で主張する。
	* ライト = (0,0,-5) から +Z を見る平行光。クアッド(world z=0.5)までの前方距離 5.5 / far 10 = 深度 0.55。
	* BuildMeshletFrustumPlanesStandardZ(標準 Z 抽出)が壊れると 1 画素も描かれず落ちる(符号の回帰網)。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowDepthRastersOrthoLightView)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshletShadowQuad");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

		// 平行光のライト空間(標準 Z): eye=(0,0,-5) から +Z を見る。ortho 半径 2 / far 10。
		constexpr float kOrthoRadius{ 2.0f };
		constexpr float kFarZ{ 10.0f };
		constexpr uint32_t kResolution{ 64 };
		const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };

		MeshletCullViewParams cullView{};
		BuildMeshletFrustumPlanesStandardZ(lightViewProj, cullView.frustumPlanes);
		cullView.orthoLod = true;
		cullView.coneCullEnabled = false; // シャドウ = CullMode::None(片面キャスター)と整合
		// lodScale = 1/texelWorldSize(テクセル = 2*radius/解像度)。
		cullView.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
		cullView.lodPixelThreshold = 0.0f; // LOD0 固定

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, scene, cullView) };
		ASSERT_GT(cullOutputs.capacity, 0u);

		rhi::TextureDesc depthDesc{};
		depthDesc.width = kResolution;
		depthDesc.height = kResolution;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 1.0f; // 標準 Z: far=1
		const RGTextureHandle shadowMap{ graph.CreateTexture(u8"MeshletShadowMap", depthDesc) };

		struct ShadowPassData
		{
			RGTextureHandle depth{};
			MeshletShadowDraw draw{};
		};
		graph.AddRasterPass<ShadowPassData>(u8"MeshletShadowCascade",
			[&](RasterPassBuilder& builder, ShadowPassData& data)
			{
				data.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap),
					rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
				data.draw = shadowPass.Declare(builder, scene, cullOutputs);
			},
			[&shadowPass, lightViewProj](
				const RenderGraphRegistry& registry, const ShadowPassData& data, rhi::CommandContext& ctx)
			{
				shadowPass.ExecuteDepth(registry, data.draw, ctx, lightViewProj);
			});

		constexpr uint64_t kDepthBytes{ kResolution * kResolution * 4ull };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kDepthBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"MeshletShadowReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MeshletShadowReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kDepthBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGTextureSRV depth{};
		};
		graph.AddComputePass<CopyData>(u8"MeshletShadowCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(shadowMap), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, shadowMap](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(shadowMap), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* depth{ static_cast<const float*>(_device->GetMappedAddress(readback)) };
		// 中心画素 = クアッド(前方距離 5.5 / far 10 = 0.55。定数バイアス 32ULP は誤差内)。
		const float center{ depth[(kResolution / 2) * kResolution + (kResolution / 2)] };
		EXPECT_NEAR(center, 0.55f, 2.0e-3f) << "ortho ライトビューの深度が期待値と不一致";
		// 四隅はクアッド外(ortho 半径 2 に対しクアッド ±0.5)= クリア値のまま。
		EXPECT_EQ(depth[0], 1.0f);
		uint32_t written{ 0 };
		for (uint32_t i = 0; i < kResolution * kResolution; ++i)
		{
			if (depth[i] < 1.0f) { ++written; }
		}
		EXPECT_GT(written, 16u) << "シャドマップに十分な画素が描かれていない(カリング/ラスタのどこかが空振り)";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(readback);
	}

	/**
	* シャドウカリングの不変条件: **coneCullEnabled=false は裏向き(backfacing)クラスタを落とさない**。
	* ライトをクアッドの裏側(コーン軸 -Z に対し +Z 側)に置くと、コーン有効ならカリングされる配置で、
	* 無効(シャドウの既定)なら生き残ることを counters[byte8](詰め後の生存クラスタ数)で両側主張する
	* (片方だけだと「コーンがそもそも効いていない」偽緑を見逃す)。シャドウは CullMode::None で
	* 片面キャスター(カーテン等の一枚板)を拾う契約なので、コーンで落とすと影が欠ける。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowCullKeepsBackfacingClusters)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshletShadowConeQuad");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

		// ライト = (0,0,5) から -Z を見る透視(標準 Z)。クアッド(コーン軸 -Z)の裏側。
		const Vector3f lightPos{ 0.0f, 0.0f, 5.0f };
		const Matrix44f lightViewProj{ MakePerspectiveStandardZ(1.0471976f, 0.1f, 20.0f)
			* MakeLightView(Vector3f{ 1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, 1.0f }, lightPos) };

		const auto runCull = [&](const bool coneCullEnabled) -> uint32_t
		{
			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanesStandardZ(lightViewProj, cullView.frustumPlanes);
			cullView.cameraPos = lightPos;
			cullView.coneCullEnabled = coneCullEnabled;
			cullView.lodScale = 0.5f * 64.0f; // fov 60° 相当の換算(このテストでは LOD に影響なし)
			cullView.lodPixelThreshold = 0.0f;

			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, scene, cullView) };

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"MeshletShadowConeReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MeshletShadowConeReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 16,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess counters{};
			};
			graph.AddComputePass<CopyData>(u8"MeshletShadowConeCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(cullOutputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				});

			graph.Compile();
			_device->WaitCpu(graph.Execute());
			uint32_t survivors{ 0 };
			std::memcpy(&survivors, static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) + 8, 4);
			_device->DestroyBuffer(readback);
			return survivors;
		};

		EXPECT_EQ(runCull(true), 0u)
			<< "コーン有効で裏向きクラスタが生き残った(テスト配置がコーンを踏んでいない = 偽緑の疑い)";
		EXPECT_GE(runCull(false), 1u)
			<< "コーン無効(シャドウ既定)で裏向きクラスタが落ちた(片面キャスターの影が欠ける)";

		meshes.ReleaseMesh(handle);
	}

	/**
	* **パンケーキング整合の回帰網**: ライト near より**手前**にあるキャスターは、レガシー同様
	* 深度 0 に潰して描かれなければならない(ラスタは depthClipEnable=false)。カリングが標準 Z の
	* near 平面で球を落とすと影が欠ける — SDSM でカスケード Z レンジが毎フレーム動く高速移動中に
	* 「カーテンの影が一瞬消えて明るくなる」実バグの最小再現。BuildMeshletShadowFrustumPlanes
	* (near 無効化)を使うことで、クアッドが ortho near の手前(ライト背後 2m)でも描かれる。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowPancakesCastersInFrontOfNearPlane)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshletPancakeQuad");
		_uploads->Flush();

		// クアッド(local z=0.5)を world z=-7 へ = ライト(eye z=-5・+Z 向き)の **near 手前 2m**。
		const Matrix44f casterTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -7.5f }) };
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, casterTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

		constexpr uint32_t kResolution{ 64 };
		constexpr float kOrthoRadius{ 2.0f };
		const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, 10.0f)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };

		MeshletCullViewParams cullView{};
		BuildMeshletShadowFrustumPlanes(lightViewProj, cullView.frustumPlanes); // near 無効化(パンケーキング整合)
		cullView.orthoLod = true;
		cullView.coneCullEnabled = false;
		cullView.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
		cullView.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, scene, cullView) };
		ASSERT_GT(cullOutputs.capacity, 0u);

		rhi::TextureDesc depthDesc{};
		depthDesc.width = kResolution;
		depthDesc.height = kResolution;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 1.0f;
		const RGTextureHandle shadowMap{ graph.CreateTexture(u8"MeshletPancakeMap", depthDesc) };

		struct ShadowPassData
		{
			RGTextureHandle depth{};
			MeshletShadowDraw draw{};
		};
		graph.AddRasterPass<ShadowPassData>(u8"MeshletPancakeCascade",
			[&](RasterPassBuilder& builder, ShadowPassData& data)
			{
				data.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap),
					rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
				data.draw = shadowPass.Declare(builder, scene, cullOutputs);
			},
			[&shadowPass, lightViewProj](
				const RenderGraphRegistry& registry, const ShadowPassData& data, rhi::CommandContext& ctx)
			{
				shadowPass.ExecuteDepth(registry, data.draw, ctx, lightViewProj);
			});

		constexpr uint64_t kDepthBytes{ kResolution * kResolution * 4ull };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kDepthBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"MeshletPancakeReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MeshletPancakeReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kDepthBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGTextureSRV depth{};
		};
		graph.AddComputePass<CopyData>(u8"MeshletPancakeCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(shadowMap), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, shadowMap](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(shadowMap), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* depth{ static_cast<const float*>(_device->GetMappedAddress(readback)) };
		// near 手前のキャスターは **深度 0 に潰されて**描かれる(depth clamp)。カリングで落ちると 1.0 のまま。
		const float center{ depth[(kResolution / 2) * kResolution + (kResolution / 2)] };
		EXPECT_EQ(center, 0.0f)
			<< "near 手前のキャスターがパンケーキングで描かれていない(カリングが落とした = 影が欠ける)";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(readback);
	}

	/**
	* **不変条件: シャドウの二相オクルージョンは影(深度)を変えてはならない**。ortho 標準 Z のライトビューで
	* disocclusion シナリオ(前フレーム = 全面オクルーダ・今フレーム = 消滅)+前フレーム別ライト行列
	* (SDSM/スナップの再投影相当)を組み、二相チェーン(相1 = prev HZB(Max)で退避 → 相1深度から
	* hzb1(Max)→ 相2復活+追記詰め → slotBase 付き追記ラスタ)の最終深度が「オクルージョン OFF」と
	* **バイト一致**することを実 GPU で主張する。復活数 counters[byte12] > 0 で空振りの偽緑も防ぐ。
	* ここが壊れる= 実機では「影がフレーム遅れで欠ける/瞬く」(over-cull)。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowTwoPhaseDepthMatchesNoOcclusion)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowTwoPhaseQuad");
		_uploads->Flush();
		// 奥のクアッドは片面と両面の 2 通り: 両面ならシーンに両面のバケットがあり、相 2 の追記(AddDepthAppendPass)が不透明のビン
		// (Docs/Design/ShadowOpaqueBins.md)を通る。片面なら従来の全体の起動を通る。
		for (const bool twoSidedBehind : { false, true })
		{
			SCOPED_TRACE(twoSidedBehind ? "two-sided behind (opaque bins)" : "single-sided behind (whole list)");

			constexpr uint32_t kResolution{ 64 };
			constexpr float kOrthoRadius{ 2.0f };
			constexpr float kFarZ{ 10.0f };
			// ライト行列 2 つ: 前フレーム P0(x+0.25 ずれ = 再投影を実際に踏む)・今フレーム P1。
			const auto makeLightViewProj = [&](float eyeX)
			{
				return MakeOrthoStandardZ(kOrthoRadius, kFarZ)
					* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
						Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ eyeX, 0.0f, -5.0f });
			};
			const Matrix44f lightViewProj0{ makeLightViewProj(0.25f) };
			const Matrix44f lightViewProj1{ makeLightViewProj(0.0f) };

			// 前フレームのシーン = ライト窓全面を覆うオクルーダ / 今フレーム = 奥クアッドのみ(オクルーダ消滅)。
			const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
			// 奥クアッドは**小さく**: footprint が粗 mip 保守化(occlusionMinHzbTexels)を踏むと「保守的に可視」
			// で退避されず、二相経路を通らない(scale 2 で実際に踏んだ = counters[byte12]==0)。
			// scale 0.6 → 球半径 0.42 world → HZB(32²)で mip2〜3 = minTexels 4 を満たし判定が実行される。
			const Matrix44f behindTransform{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 3.5f } ) };

			MeshFeature occMeshes{ *_device };
			const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
			MeshletScene occScene{ *_device };
			occScene.Update(occMeshes);

			MeshFeature meshes{ *_device };
			MeshMaterialBinding backBinding{ MakeDefaultBinding() };
			backBinding.twoSided = twoSidedBehind;
			const MeshHandle back{ meshes.AcquireMesh(_resource, { backBinding }, behindTransform) };
			// 前フレームのオクルーダ(z=0.5)より光に近いクアッド(z=-1.0)= 相 1 で生き残る(相 1 の生存数 n1 > 0。相 2 の追記の先頭 = n1 を
			// 足し忘れると相 1 の区画を読み直して復活分が描かれない = 検出できるように)。
			const MeshHandle front{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.5f, 0.5f, 1.0f }, Quaternion::Identity, Vector3f{ 1.0f, 0.0f, -1.5f })) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

			const auto makeView = [&](const Matrix44f& viewProj, RGTextureHandle hzb, uint16_t levels,
				const Matrix44f& hzbViewProj, const bool twoPhase)
			{
				MeshletCullViewParams v{};
				BuildMeshletFrustumPlanesStandardZ(viewProj, v.frustumPlanes);
				v.orthoLod = true;
				v.coneCullEnabled = false;
				v.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
				v.lodPixelThreshold = 0.0f;
				if (hzb.IsValid())
				{
					v.hzb = hzb;
					v.hzbWidth = HzbPass::HalfDimension(kResolution);
					v.hzbHeight = HzbPass::HalfDimension(kResolution);
					v.hzbMipCount = levels;
					v.occlusionEnabled = true;
					v.occlusionOrtho = true; // 標準 Z: Max 縮小 HZB・nearest > farthest 判定
					v.occlusionMinHzbTexels = 4;
					v.prevViewProj = hzbViewProj;
					v.twoPhaseDeferred = twoPhase;
				}
				return v;
			};

			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
			HzbPass prevHzbPass{ *_device, *_shaders, *_psoCache };
			HzbPass curHzbPass{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };

			const uint16_t hzbLevels{ HzbPass::ComputeLevelCount(kResolution, kResolution) };
			const auto makeShadowMap = [&](const char8_t* name)
			{
				rhi::TextureDesc desc{};
				desc.width = kResolution;
				desc.height = kResolution;
				desc.format = rhi::TextureFormat::D32_Float;
				desc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				desc.clearDepth = 1.0f; // 標準 Z: far=1
				return graph.CreateTexture(name, desc);
			};
			const auto makeHzbTexture = [&](const char8_t* name)
			{
				rhi::TextureDesc desc{};
				desc.width = HzbPass::HalfDimension(kResolution);
				desc.height = HzbPass::HalfDimension(kResolution);
				desc.format = rhi::TextureFormat::R32_Float;
				desc.numMipLevels = static_cast<uint8_t>(hzbLevels);
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				return graph.CreateTexture(name, desc);
			};
			const auto addShadowRaster = [&](const MeshletScene& rasterScene, const MeshletCullOutputs& cullOut,
				const Matrix44f& viewProj, RGTextureHandle shadowMap)
			{
				struct PassData
				{
					MeshletShadowDraw draw{};
				};
				graph.AddRasterPass<PassData>(u8"ShadowTwoPhaseRaster",
					[&](RasterPassBuilder& builder, PassData& data)
					{
						(void)builder.UseDepthTarget(graph.CreateDSV(shadowMap),
							rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
						data.draw = shadowPass.Declare(builder, rasterScene, cullOut);
					},
					[&shadowPass, viewProj](
						const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
					{
						shadowPass.ExecuteDepth(registry, data.draw, ctx, viewProj);
					});
			};

			// ---- 前フレーム(P0): オクルーダを描き、prev HZB(Max 縮小)を生成。 ----
			const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene,
				makeView(lightViewProj0, RGTextureHandle{}, 0, lightViewProj0, false)) };
			const RGTextureHandle occMap{ makeShadowMap(u8"ShadowTwoPhaseOccMap") };
			addShadowRaster(occScene, occCull, lightViewProj0, occMap);
			const RGTextureHandle prevHzb{ makeHzbTexture(u8"ShadowTwoPhasePrevHzb") };
			prevHzbPass.AddPassInto(graph, occMap, kResolution, kResolution, prevHzb, hzbLevels, SpdReduction::Max);

			// ---- (a) リファレンス: 今フレーム(P1)・オクルージョン OFF。 ----
			const MeshletCullOutputs refCull{ cull.AddPasses(graph, scene,
				makeView(lightViewProj1, RGTextureHandle{}, 0, lightViewProj1, false)) };
			const RGTextureHandle refMap{ makeShadowMap(u8"ShadowTwoPhaseRefMap") };
			addShadowRaster(scene, refCull, lightViewProj1, refMap);

			// ---- (b) 二相: 相1(prev HZB × P0)→ hzb1(Max)→ 相2復活+追記詰め → 追記ラスタ。 ----
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene,
				makeView(lightViewProj1, prevHzb, hzbLevels, lightViewProj0, true)) };
			const RGTextureHandle twoPhaseMap{ makeShadowMap(u8"ShadowTwoPhaseMap") };
			addShadowRaster(scene, cull1, lightViewProj1, twoPhaseMap);
			const RGTextureHandle hzb1{ makeHzbTexture(u8"ShadowTwoPhaseHzb1") };
			curHzbPass.AddPassInto(graph, twoPhaseMap, kResolution, kResolution, hzb1, hzbLevels, SpdReduction::Max);
			const MeshletCullViewParams hzb1View{ makeView(lightViewProj1, hzb1, hzbLevels, lightViewProj1, false) };
			const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1, hzb1View) };
			ASSERT_TRUE(deferredOut.meshDispatchArgs.IsValid());
			shadowPass.AddDepthAppendPass(graph, scene, cull1, deferredOut, twoPhaseMap, lightViewProj1);

			// ---- readback: 深度 2 枚(64x64 D32 = 行 256B ぴったり)+ counters(16B)。 ----
			constexpr uint64_t kDepthBytes{ 64ull * 256 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kDepthBytes * 2 + 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"ShadowTwoPhaseReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowTwoPhaseReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kDepthBytes * 2 + 16,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGTextureSRV refDepth{};
				RGTextureSRV twoPhaseDepth{};
				RGBufferReadAccess counters{};
			};
			graph.AddComputePass<CopyData>(u8"ShadowTwoPhaseCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.refDepth = builder.Read(graph.CreateSRV(refMap), rhi::PipelineAccess::CopySrc);
					data.twoPhaseDepth = builder.Read(graph.CreateSRV(twoPhaseMap), rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, refMap, twoPhaseMap](
					const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(refMap), 0, 0);
					ctx.CopyTextureToBuffer(readback, kDepthBytes, registry.GetTexture(twoPhaseMap), 0, 0);
					ctx.CopyBuffer(readback, kDepthBytes * 2, registry.GetBuffer(data.counters), 0, 16);
				});

			graph.Compile();
			_device->WaitCpu(graph.Execute());

			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			const auto* refDepth{ reinterpret_cast<const float*>(bytes) };
			uint32_t written{ 0 };
			for (uint32_t i = 0; i < 64 * 64; ++i)
			{
				if (refDepth[i] < 1.0f) { ++written; }
			}
			EXPECT_GT(written, 16u) << "リファレンス影に幾何が無い(テストシーンが不成立 = 空振り)";

			const auto* counters{ reinterpret_cast<const uint32_t*>(bytes + kDepthBytes * 2) };
			EXPECT_GT(counters[3], 0u) << "相2 の復活数(counters[byte12])が 0 = prev HZB が退避させていない(空振り)";
			EXPECT_GT(counters[2], 0u) << "前提: 相 1 の生存数(counters[byte8])が 0 = 相 2 の追記の先頭が 0 で、先頭の扱いの誤りを検出できない";

			EXPECT_EQ(0, std::memcmp(bytes, bytes + kDepthBytes, kDepthBytes))
				<< "シャドウ二相の最終深度がオクルージョン OFF と不一致(影の over-cull または二重描画)";

			meshes.ReleaseMesh(front);
			meshes.ReleaseMesh(back);
			occMeshes.ReleaseMesh(occ);
			_device->DestroyBuffer(readback);
		}
	}

	/**
	* **受光面再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2 の中核)**: メインビューのシーン深度を
	* カスケード空間へ散布した受光面 HZB(Max・標準 Z)で、「可視受光面の全部より奥のキャスター =
	* その影はどの可視画素にも届かない」を単相でカリングできることを実 GPU で主張する。
	* 出典: GDC2026 Anvil MicroPoly p48(scene depth reprojection into shadow HZB)。
	*
	* シーン: 受光面 = 画面全体を覆う大クアッド(z=0.5)。キャスター2枚 = 受光面より奥(z=4.0・culled)と
	* 受光面とライトの間(z=-2.0・kept)。オクルージョン OFF は 2 枚とも生存 → 再投影 ON で 1 枚に減る。
	*/
	TEST_F(MeshletVisBufferTest, ShadowReceiverReprojectionCullsCastersBehindVisibleReceivers)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowReprojQuad");
		_uploads->Flush();

		constexpr uint32_t kMainRes{ 64 };
		constexpr uint32_t kShadowRes{ 64 };
		constexpr float kOrthoRadius{ 2.0f };
		constexpr float kFarZ{ 10.0f };

		// メインカメラ(既存テストと同じ姿勢)。受光面クアッド(scale 20 = 画面全体・plane z=0.5)だけを描く。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f mainViewProj{ viewToClip * worldToView };

		MeshFeature receiverMeshes{ *_device };
		const Matrix44f receiverTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) }; // plane z=0.5
		const MeshHandle receiver{ receiverMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, receiverTransform) };
		MeshletScene receiverScene{ *_device };
		receiverScene.Update(receiverMeshes);
		ASSERT_GT(receiverScene.VisibleMeshletCapacity(), 0u);

		// キャスター 2 枚(メイン深度には入れない = 影しか役目がない)。ライトは z=-5 から +Z を見る。
		MeshFeature casterMeshes{ *_device };
		const MeshHandle behindCaster{ casterMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 3.5f })) }; // plane z=4.0
		const MeshHandle frontCaster{ casterMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.5f })) }; // plane z=-2.0
		MeshletScene casterScene{ *_device };
		casterScene.Update(casterMeshes);
		ASSERT_GT(casterScene.VisibleMeshletCapacity(), 0u);

		const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass mainRaster{ *_device, *_shaders, *_psoCache };
		CascadedShadowRenderer shadowRenderer{ *_device, *_shaders, *_psoCache };
		shadowRenderer.Settings().resolution = kShadowRes; // 散布格子 = max(64, bit_ceil(64)/4) = 64
		RenderGraph graph{ *_device, *_pool };

		// ---- メイン深度: 受光面クアッドを実際にラスタして今フレームのシーン深度を作る。 ----
		MeshletCullViewParams mainCullView{};
		BuildMeshletFrustumPlanes(mainViewProj, mainCullView.frustumPlanes);
		mainCullView.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		mainCullView.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
		mainCullView.lodScale = 0.5f * static_cast<float>(kMainRes);
		mainCullView.lodPixelThreshold = 0.0f;
		const MeshletCullOutputs mainCull{ cull.AddPasses(graph, receiverScene, mainCullView) };
		const VisBufferOutput mainVis{ mainRaster.AddPass(graph, kMainRes, kMainRes, receiverScene, mainCull, mainViewProj) };

		// ---- 受光面 HZB(散布 → 変換 → SPD Max)。 ----
		MeshletShadowContext reprojContext{};
		reprojContext.occlusionReproject = true;
		reprojContext.sceneDepth = mainVis.depth;
		reprojContext.sceneWidth = kMainRes;
		reprojContext.sceneHeight = kMainRes;
		reprojContext.invMainViewProj = mainViewProj.InverseFast();
		const CascadedShadowRenderer::ReceiverHzbSet receivers{
			shadowRenderer.AddReceiverHzbPasses(graph, reprojContext, 1, &lightViewProj) };
		ASSERT_TRUE(receivers.valid);
		ASSERT_TRUE(receivers.hzb[0].IsValid());

		// ---- カスケードカリング(renderer の結線と同じパラメータ)を occlusion OFF / 再投影 ON で 2 回。 ----
		const auto makeShadowCullView = [&](const bool reproject)
		{
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(lightViewProj, v.frustumPlanes); // near 無効化(パンケーキング整合)
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = static_cast<float>(kShadowRes) / (2.0f * kOrthoRadius);
			v.lodPixelThreshold = 0.0f;
			if (reproject)
			{
				v.hzb = receivers.hzb[0];
				v.hzbWidth = receivers.hzbDim;
				v.hzbHeight = receivers.hzbDim;
				v.hzbMipCount = receivers.hzbLevels;
				v.occlusionEnabled = true;
				v.occlusionOrtho = true; // 標準 Z: Max 縮小 HZB・nearest > farthest 判定
				v.occlusionMinHzbTexels = 4; // 小解像度テストでは粗 mip 保守化を無効化
				v.prevViewProj = lightViewProj; // 受光面 HZB は今フレームのカスケード空間
			}
			return v;
		};
		const MeshletCullOutputs refCull{ cull.AddPasses(graph, casterScene, makeShadowCullView(false)) };
		const MeshletCullOutputs reprojCull{ cull.AddPasses(graph, casterScene, makeShadowCullView(true)) };

		// ---- readback: counters ×2(各 16B。[byte8] = 詰め後の生存クラスタ数)。 ----
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 32,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"ShadowReprojReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowReprojReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = 32, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGBufferReadAccess refCounters{};
			RGBufferReadAccess reprojCounters{};
		};
		graph.AddComputePass<CopyData>(u8"ShadowReprojCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.refCounters = builder.Read(refCull.counters, rhi::PipelineAccess::CopySrc);
				data.reprojCounters = builder.Read(reprojCull.counters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.refCounters), 0, 16);
				ctx.CopyBuffer(readback, 16, registry.GetBuffer(data.reprojCounters), 0, 16);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* counters{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
		const uint32_t refSurvivors{ counters[2] };        // occlusion OFF の生存クラスタ数
		const uint32_t reprojSurvivors{ counters[4 + 2] }; // 再投影 ON の生存クラスタ数
		EXPECT_EQ(refSurvivors, 2u) << "OFF 基準で 2 キャスターが生存していない(テスト前提が不成立)";
		EXPECT_EQ(reprojSurvivors, 1u)
			<< "受光面再投影の期待と不一致(受光面より奥=culled / ライト側=kept で 1 のはず。"
			<< " ref=" << refSurvivors << " reproj=" << reprojSurvivors << ")";

		casterMeshes.ReleaseMesh(frontCaster);
		casterMeshes.ReleaseMesh(behindCaster);
		receiverMeshes.ReleaseMesh(receiver);
		_device->DestroyBuffer(readback);
	}

	/**
	* 受光面の再投影(r.Shadow.Meshlet.Occlusion 2)を **GPU フィット SDSM の経路**で動かす(Docs/Design/ShadowReceiverReprojectionGpuFit.md):
	* 散布(CsReceiverScatter)と遮蔽判定(IsOccludedByHzb)がカスケード行列をフィットバッファから読み、CPU の行列で動かした結果と一致する。
	* 読み方の誤り(列の転置・区画の取り違え)を見逃さないよう、光を傾け、受光面は画面の半分(x >= 0)だけ、キャスターは中心から外し、
	* フィットバッファのカスケード 0 の区画には別の行列を入れてカスケード 1 を使う。
	* キャスター 4 枚: A = 受光面の奥 / B = 受光面の手前で影が見えている受光面に落ちる / C = 手前だが影が受光面の無い所へ落ちる /
	* D = 影が右下へ落ちる(行列の x と y を取り違えると受光面が上半分に化けて採否が変わる)。カスケード 0 の区画の行列は大きくずらす。
	* 消えるもの・残るものの両方がある(自明でない)ことを前提にして、GPU フィットの経路が CPU の行列の経路と一致することを確かめる。
	*/
	TEST_F(MeshletVisBufferTest, ShadowReceiverReprojectionReadsGpuFitCascade)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowReprojFitQuad");
		_uploads->Flush();

		constexpr uint32_t kMainRes{ 64 };
		constexpr uint32_t kShadowRes{ 64 };
		constexpr float kOrthoRadius{ 3.0f };
		constexpr float kFarZ{ 12.0f };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f mainViewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) * cameraToWorld.InverseFast() };

		MeshFeature receiverMeshes{ *_device };
		const MeshHandle receiver{ receiverMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 10.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f{ 5.0f, 0.0f, 0.0f })) }; // z=0.5・x∈[0,10]
		MeshletScene receiverScene{ *_device };
		receiverScene.Update(receiverMeshes);

		MeshFeature casterMeshes{ *_device };
		const auto acquireCaster = [&](const Vector3f& position)
		{
			return casterMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.4f, 0.4f, 1.0f }, Quaternion::Identity, position));
		};
		const MeshHandle casterA{ acquireCaster(Vector3f{ 0.7f, 0.3f, 4.0f }) };    // z=4.5 受光面の奥(傾いた受光面の深さの幅より十分奥)
		const MeshHandle casterB{ acquireCaster(Vector3f{ 0.7f, 0.3f, -1.5f }) };   // z=-1.0 影は (1.15, 0.6) 付近の受光面へ
		const MeshHandle casterC{ acquireCaster(Vector3f{ -2.0f, -0.3f, -1.5f }) }; // z=-1.0 影は x≈-1.5(受光面なし・見えている受光面から十分離す)
		const MeshHandle casterD{ acquireCaster(Vector3f{ 0.9f, -1.0f, -1.5f }) };  // z=-1.0 影は右下(右半分の受光面には落ちるが、x と y を取り違えた上半分には落ちない)
		MeshletScene casterScene{ *_device };
		casterScene.Update(casterMeshes);

		// 光は 2 通り: 傾けた光(プローブ側の読み方 = 転置・区画の取り違えを検出)と、軸に沿った光(受光面の右半分がそのまま
		// 影マップの片側になる = 散布側で x と y の列を取り違えると受光面が化けて C・D の採否が変わる)。
		const float lodScale{ static_cast<float>(kShadowRes) / (2.0f * kOrthoRadius) };
		for (const Vector3f& lightDirection : { Vector3f{ 0.3f, 0.2f, 1.0f }, Vector3f{ 0.0f, 0.0f, 1.0f } })
		{
			const bool tilted{ lightDirection.GetX() != 0.0f };
			SCOPED_TRACE(tilted ? "tilted light" : "axis-aligned light");
			// 右手系の基底(エンジンと同じ作り)。
			const Vector3f forward{ lightDirection.NormalizedUnsafe() };
			const Vector3f right{ Vector3f::Cross(forward, Vector3f{ 0.0f, 1.0f, 0.0f }).NormalizedUnsafe() };
			const Vector3f up{ Vector3f::Cross(right, forward) };
			const Vector3f back{ -forward.GetX(), -forward.GetY(), -forward.GetZ() };
			const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ) * MakeLightView(right, up, back, forward * -6.0f) };
			const Matrix44f wrongViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ)
				* MakeLightView(right, up, back, forward * -6.0f + right * 4.0f + up * 4.0f) };

			// フィットバッファ(ShadowCascadeFit.slang のレイアウト: カスケードごと 256B。+0 viewProj / +72 lodScale / +80 平面 6 枚)。
			std::vector<uint8_t> fitBytes(1024, 0);
			const auto writeBlock = [&](const uint32_t cascade, const Matrix44f& viewProj)
			{
				uint8_t* block{ fitBytes.data() + cascade * 256 };
				std::memcpy(block, &viewProj, 64);
				std::memcpy(block + 72, &lodScale, 4);
				float planes[6][4]{};
				BuildMeshletShadowFrustumPlanes(viewProj, planes);
				std::memcpy(block + 80, planes, sizeof(planes));
			};
			writeBlock(0, wrongViewProj);
			writeBlock(1, lightViewProj);
			const rhi::BufferHandle fitBuffer{ _device->CreateBuffer({ .sizeInBytes = fitBytes.size(),
				.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly,
				.debugName = u8"ShadowReprojFitBuffer" }) };
			{
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = fitBytes.size(),
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ShadowReprojFitStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), fitBytes.data(), fitBytes.size());
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(fitBuffer, 0, staging, 0, fitBytes.size());
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
			}

			ReceiverReprojRun run{};
			run.mainViewProj = mainViewProj;
			run.receiverScene = &receiverScene;
			run.casterScene = &casterScene;
			run.lightViewProj = lightViewProj;
			run.lodScale = lodScale;
			ReceiverReprojRun offRun{ run };
			offRun.reproject = false;
			const std::array<uint32_t, 4> off{ RunReceiverReproj(offRun, kMainRes, kShadowRes) };
			std::vector<uint32_t> cpuSurvivors{};
			const std::array<uint32_t, 4> cpu{ RunReceiverReproj(run, kMainRes, kShadowRes, &cpuSurvivors) };
			run.fitBuffer = fitBuffer;
			run.fitCascade = 1;
			std::vector<uint32_t> fitSurvivors{};
			const std::array<uint32_t, 4> fit{ RunReceiverReproj(run, kMainRes, kShadowRes, &fitSurvivors) };
			EXPECT_EQ(off[2], 4u) << "前提: 遮蔽なしなら 4 枚とも残る";
			// 前提: 結果が自明でない(受光面の再投影で消えるものと残るものがある)。傾けた光では受光面の深さが影マップ上で斜めに変わり、
			// 粗い HZB は保守側(残す側)に倒れるので、個々のキャスターの採否は配置の細部に依存する = CPU の経路を基準にする。
			EXPECT_LT(cpu[2], off[2]) << "前提: CPU の行列の受光面の再投影で 1 枚も消えない";
			EXPECT_GT(cpu[2], 0u) << "前提: CPU の行列の受光面の再投影で全部消えた(受光面 HZB が空)";
			if (!tilted)
			{
				// 軸に沿った光: A(奥)と C(影が受光面の無い所)が消え、B と D(影が右半分の受光面)が残る。
				EXPECT_EQ(cpuSurvivors, (std::vector<uint32_t>{ 1u, 3u })) << "前提: 軸に沿った光では B と D だけが残るはず";
			}
			EXPECT_EQ(fit[0], cpu[0]) << "GPU フィットの経路で可視インスタンス数が CPU の行列の経路と違う(行列の読み方・区画の誤り)";
			EXPECT_EQ(fit[2], cpu[2]) << "GPU フィットの経路で生存クラスタ数が CPU の行列の経路と違う(行列の読み方・区画の誤り)";
			EXPECT_EQ(fitSurvivors, cpuSurvivors) << "GPU フィットの経路で残ったキャスターが CPU の行列の経路と違う(行列の読み方・区画の誤り)";
			// 本番の CSM と同じ一括カリング(AddMultiViewPasses)でも同じ結果(定数の受け渡しの漏れを検出)。
			run.multiView = true;
			std::vector<uint32_t> multiSurvivors{};
			(void)RunReceiverReproj(run, kMainRes, kShadowRes, &multiSurvivors);
			EXPECT_EQ(multiSurvivors, cpuSurvivors) << "一括カリング(AddMultiViewPasses)の GPU フィットの経路で残ったキャスターが違う";
			_device->DestroyBuffer(fitBuffer);
		}

		casterMeshes.ReleaseMesh(casterD);
		casterMeshes.ReleaseMesh(casterC);
		casterMeshes.ReleaseMesh(casterB);
		casterMeshes.ReleaseMesh(casterA);
		receiverMeshes.ReleaseMesh(receiver);
	}

	/**
	* 受光面の再投影はキャスターを**今フレームの位置**で判定する(受光面 HZB は今フレームのもの)。前フレームは受光面の奥(影が見えない)・
	* 今フレームは受光面の手前へ動いたキャスターが残ること。前フレームの位置で判定すると消える(= 修正前の不具合。前提として確かめる)。
	*/
	TEST_F(MeshletVisBufferTest, ShadowReceiverReprojectionUsesCurrentCasterPosition)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowReprojMoveQuad");
		_uploads->Flush();

		constexpr uint32_t kRes{ 64 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		MeshFeature receiverMeshes{ *_device };
		const MeshHandle receiver{ receiverMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		MeshletScene receiverScene{ *_device };
		receiverScene.Update(receiverMeshes);

		// 前フレーム: 受光面の奥(z=4.0)。今フレーム: 受光面とライトの間(z=-2.0)。
		MeshFeature casterMeshes{ *_device };
		const MeshHandle caster{ casterMeshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 3.5f })) };
		casterMeshes.EndFrame(); // 前フレームの変換を確定させる
		casterMeshes.SetTransform(caster,
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -2.5f }));
		MeshletScene casterScene{ *_device };
		casterScene.Update(casterMeshes);

		ReceiverReprojRun run{};
		run.mainViewProj = Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) * cameraToWorld.InverseFast();
		run.receiverScene = &receiverScene;
		run.casterScene = &casterScene;
		run.lightViewProj = MakeOrthoStandardZ(2.0f, 10.0f)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f });
		run.lodScale = static_cast<float>(kRes) / 4.0f;
		run.currentFrame = false;
		const std::array<uint32_t, 4> prevPosition{ RunReceiverReproj(run, kRes, kRes) };
		run.currentFrame = true;
		const std::array<uint32_t, 4> currentPosition{ RunReceiverReproj(run, kRes, kRes) };
		EXPECT_EQ(prevPosition[2], 0u) << "前提: 前フレームの位置(受光面の奥)で判定すると消える";
		EXPECT_EQ(currentPosition[2], 1u) << "今フレームは受光面の手前に来たキャスターが消えた(前フレームの位置で判定している)";
		run.multiView = true; // 本番の CSM と同じ一括カリングでも今フレームの位置で判定する
		const std::array<uint32_t, 4> multiCurrent{ RunReceiverReproj(run, kRes, kRes) };
		EXPECT_EQ(multiCurrent[2], 1u) << "一括カリング(AddMultiViewPasses)で今フレームの位置の印が渡っていない";

		casterMeshes.ReleaseMesh(caster);
		receiverMeshes.ReleaseMesh(receiver);
	}

	/**
	* 受光面の再投影で、**深度に無い受光面**(半透明・水面・粒・髪)を格子へ印す(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。
	* 半透明のクアッド(深度に入らない)の手前のキャスター A は、印が無いと「受光面ゼロ」で消える(= 半透明に落ちる影が欠ける)。
	* 印すと残る。半透明の奥のキャスター B は印しても消える(= 印は面の位置で、カリングを丸ごと止めてはいない)。
	* 不透明の受光面の手前のキャスター C は常に残る(散布の経路はそのまま)。
	* 印の経路 3 つを同じ期待で確かめる: (1) MeshFeature が ShadowReceiver リストへ出した packet を主ビューでラスタ(CPU の行列)、
	* (2) 同じ packet を GPU フィット SDSM の経路(フィットバッファのカスケード 1。カスケード 0 には別の行列)、(3) 境界箱(粒・髪の経路)。
	*/
	TEST_F(MeshletVisBufferTest, ShadowReceiverReprojectionMarksForwardReceivers)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowReprojForwardQuad");
		_uploads->Flush();

		constexpr uint32_t kRes{ 64 };
		constexpr float kOrthoRadius{ 2.0f };
		constexpr float kFarZ{ 10.0f };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f mainViewProj{ viewToClip * worldToView };
		const MeshMaterialBinding opaqueBinding{ MakeDefaultBinding() }; // _materialShaders を作る

		// 不透明の受光面(深度に入る): 右寄りの小さいクアッド(plane z=4・x∈[1.2,1.6])。
		MeshFeature receiverMeshes{ *_device };
		const MeshHandle opaqueReceiver{ receiverMeshes.AcquireMesh(_resource, { opaqueBinding },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.4f, 0.4f, 1.0f }, Quaternion::Identity, Vector3f{ 1.4f, 0.0f, 3.5f })) };
		MeshletScene receiverScene{ *_device };
		receiverScene.Update(receiverMeshes);

		// 半透明の受光面(深度に入らない): 左寄りのクアッド(plane z=2・x∈[-1.4,-0.6])。本番と同じく MeshFeature の収集で packet を作る。
		MeshMaterialBinding translucentBinding{};
		translucentBinding.translucent = true;
		translucentBinding.forwardPipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::TranslucentForward);
		ASSERT_TRUE(translucentBinding.forwardPipeline.IsValid());
		MeshFeature translucentMeshes{ *_device };
		const MeshHandle translucentReceiver{ translucentMeshes.AcquireMesh(_resource, { translucentBinding },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.8f, 0.8f, 1.0f }, Quaternion::Identity, Vector3f{ -1.0f, 0.0f, 1.5f })) };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
		PerViewConstants perView{};
		perView.viewProj = mainViewProj;
		perView.invViewProj = mainViewProj.InverseFast();
		perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		perView.prevViewProj = mainViewProj;
		perView.prevInvViewProj = perView.invViewProj;
		perView.invViewProjUnjittered = perView.invViewProj;
		// b1(主ビュー)は packet が運ぶ GPU アドレス。グラフを何度も回すので transient リングではなく専用の upload バッファに置く。
		const rhi::BufferHandle viewConstants{ _device->CreateBuffer({ .sizeInBytes = (sizeof(PerViewConstants) + 255) / 256 * 256,
			.usage = rhi::BufferUsage::Constant, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ShadowReprojForwardView" }) };
		std::memcpy(_device->GetMappedAddress(viewConstants), &perView, sizeof(PerViewConstants));
		RenderView view{};
		view.SetDimensions(kRes, kRes);
		view.SetViewTransforms(worldToView, viewToClip);
		view.SetViewConstants(_device->GetGpuAddress(viewConstants));
		DrawListMask mask{};
		mask.Set(DrawListTags::ShadowReceiver);
		view.SetDrawListMask(mask);
		translucentMeshes.CollectDrawPackets(view);
		ASSERT_EQ(view.GetDrawPacketCount(DrawListTags::ShadowReceiver), 1u) << "半透明のサブメッシュが ShadowReceiver リストに出ていない";
		EXPECT_EQ(view.GetDrawList(DrawListTags::ShadowReceiver)[0].sortKey, ShadowReceiverPacketKind::Mesh);

		// キャスター(メイン深度には入れない)。ライトは z=-5 から +Z を見る(z が大きいほど奥)。
		MeshFeature casterMeshes{ *_device };
		const auto acquireCaster = [&](const Vector3f& position)
		{
			return casterMeshes.AcquireMesh(_resource, { opaqueBinding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.3f, 0.3f, 1.0f }, Quaternion::Identity, position));
		};
		const MeshHandle casterA{ acquireCaster(Vector3f{ -1.0f, 0.0f, 0.5f }) }; // z=1 半透明の手前(影は半透明に落ちる)
		const MeshHandle casterB{ acquireCaster(Vector3f{ -1.0f, 0.0f, 2.5f }) }; // z=3 半透明の奥
		const MeshHandle casterC{ acquireCaster(Vector3f{ 1.4f, 0.0f, 2.5f }) };  // z=3 不透明の受光面(z=4)の手前
		MeshletScene casterScene{ *_device };
		casterScene.Update(casterMeshes);

		const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };
		const float lodScale{ static_cast<float>(kRes) / (2.0f * kOrthoRadius) };
		ReceiverReprojRun run{};
		run.mainViewProj = mainViewProj;
		run.receiverScene = &receiverScene;
		run.casterScene = &casterScene;
		run.lightViewProj = lightViewProj;
		run.lodScale = lodScale;

		ReceiverReprojRun offRun{ run };
		offRun.reproject = false;
		const std::array<uint32_t, 4> off{ RunReceiverReproj(offRun, kRes, kRes) };
		EXPECT_EQ(off[2], 3u) << "前提: 遮蔽なしなら 3 枚とも残る";

		std::vector<uint32_t> unmarked{};
		(void)RunReceiverReproj(run, kRes, kRes, &unmarked);
		EXPECT_EQ(unmarked, (std::vector<uint32_t>{ 2u })) << "前提: 印が無いと半透明の手前の A も消える(C だけ残る)";

		const std::vector<uint32_t> expected{ 0u, 2u }; // A と C(B は半透明の奥なので消える)
		run.forwardReceivers = view.GetDrawList(DrawListTags::ShadowReceiver);
		std::vector<uint32_t> packetMarked{};
		(void)RunReceiverReproj(run, kRes, kRes, &packetMarked);
		EXPECT_EQ(packetMarked, expected) << "半透明の面の印(packet のラスタ・CPU の行列)が効いていない / 面より奥まで印している";
		// 本番の async(r.Shadow.Meshlet.Async 1): 印のラスタ(グラフィックス)→ 散布・変換・SPD・カリング(compute)。
		ReceiverReprojRun asyncRun{ run };
		asyncRun.asyncCompute = true;
		asyncRun.multiView = true;
		std::vector<uint32_t> asyncMarked{};
		(void)RunReceiverReproj(asyncRun, kRes, kRes, &asyncMarked);
		EXPECT_EQ(asyncMarked, expected) << "async compute の経路(印 = グラフィックス → 散布 = compute)で印が散布・カリングへ届いていない";

		// GPU フィット SDSM の経路: 印の PS がフィットバッファのカスケード 1 の行列を読む(カスケード 0 には別の行列)。
		{
			const Matrix44f wrongViewProj{ MakeOrthoStandardZ(kOrthoRadius, kFarZ)
				* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 3.0f, 3.0f, -5.0f }) };
			std::vector<uint8_t> fitBytes(1024, 0);
			const auto writeBlock = [&](const uint32_t cascade, const Matrix44f& viewProj)
			{
				uint8_t* block{ fitBytes.data() + cascade * 256 };
				std::memcpy(block, &viewProj, 64);
				std::memcpy(block + 72, &lodScale, 4);
				float planes[6][4]{};
				BuildMeshletShadowFrustumPlanes(viewProj, planes);
				std::memcpy(block + 80, planes, sizeof(planes));
			};
			writeBlock(0, wrongViewProj);
			writeBlock(1, lightViewProj);
			const rhi::BufferHandle fitBuffer{ _device->CreateBuffer({ .sizeInBytes = fitBytes.size(),
				.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly,
				.debugName = u8"ShadowReprojForwardFitBuffer" }) };
			const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = fitBytes.size(),
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ShadowReprojForwardFitStaging" }) };
			std::memcpy(_device->GetMappedAddress(staging), fitBytes.data(), fitBytes.size());
			rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(fitBuffer, 0, staging, 0, fitBytes.size());
			context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
			rhi::CommandContext* contexts[]{ context };
			_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			_device->DestroyBuffer(staging);

			ReceiverReprojRun fitRun{ run };
			fitRun.fitBuffer = fitBuffer;
			fitRun.fitCascade = 1;
			std::vector<uint32_t> fitMarked{};
			(void)RunReceiverReproj(fitRun, kRes, kRes, &fitMarked);
			EXPECT_EQ(fitMarked, expected) << "GPU フィットの経路で半透明の面の印がフィットバッファの行列で投影されていない";
			_device->DestroyBuffer(fitBuffer);
		}

		// 境界箱の経路(粒・髪): 半透明クアッドを包む薄い箱。箱の最遠 z = 2.05 < B の手前の z(≈2.79)= B は消えたまま。
		const BoxSphereBounds box{ .center = Vector3f{ -1.0f, 0.0f, 2.0f }, .boxHalfExtent = Vector3f{ 0.4f, 0.4f, 0.05f },
			.sphereRadius = 0.57f };
		ReceiverReprojRun boundsRun{ run };
		boundsRun.forwardReceivers = {};
		boundsRun.receiverBounds = Span<const BoxSphereBounds>{ &box, 1 };
		std::vector<uint32_t> boundsMarked{};
		(void)RunReceiverReproj(boundsRun, kRes, kRes, &boundsMarked);
		EXPECT_EQ(boundsMarked, expected) << "境界箱の印(粒・髪の経路)が効いていない / 箱より奥まで印している";

		// 受光面を広げる距離(影の参照 = 法線オフセット + PCF + 双線形が受光点から横へ届く分): 不透明の受光面(x ≤ 1.6)の縁から
		// 0.1(1.6 影テクセル)外にある小さいキャスター E は、footprint に受光面が無いので広げないと消える。届く距離 5 影テクセル
		// (0.31)まで広げると残る(受光面の縁の画素の PCF が E のテクセルを読む = 消すと影の縁が変わる)。
		{
			MeshFeature edgeCasterMeshes{ *_device };
			const MeshHandle casterE{ edgeCasterMeshes.AcquireMesh(_resource, { opaqueBinding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.05f, 0.05f, 0.05f }, Quaternion::Identity, Vector3f{ 1.735f, 0.0f, 2.975f })) };
			MeshletScene edgeCasterScene{ *_device };
			edgeCasterScene.Update(edgeCasterMeshes);
			ReceiverReprojRun edgeRun{ run };
			edgeRun.casterScene = &edgeCasterScene;
			edgeRun.receiverReachTexels = 0;
			std::vector<uint32_t> notDilated{};
			(void)RunReceiverReproj(edgeRun, kRes, kRes, &notDilated);
			EXPECT_TRUE(notDilated.empty()) << "前提: 受光面を広げなければ縁の外のキャスター E は消える";
			edgeRun.receiverReachTexels = 5;
			std::vector<uint32_t> dilated{};
			(void)RunReceiverReproj(edgeRun, kRes, kRes, &dilated);
			EXPECT_EQ(dilated, (std::vector<uint32_t>{ 0u })) << "受光面を影の参照の届く距離だけ広げていない(縁の PCF が読むキャスター E が消えた)";
			edgeCasterMeshes.ReleaseMesh(casterE);
		}

		// WPO のマテリアル(cook 産の頂点ステージ = 頂点オフセット): packet が運ぶ印の PSO(生成 VS + PsReceiverMarkMaterial)で
		// 変位後の面を印す。テストの VS(VsMeshGBufferObjectOffsetTest)はワールド +Z へ 0.25 ずらす = 半透明の面は z=2 → 2.25。
		// 小さいキャスター D(z=2.15。境界球の手前 ≈ 2.12)は、変位前の面(z=2)で印すと「受光面の奥」で消え、変位後の面なら残る。
		{
			MaterialSystem materials{ *_device };
			const uint32_t paramOffset{ materials.Register(GpuMaterial{}) };
			{
				RenderGraph flushGraph{ *_device, *_pool };
				materials.Flush(flushGraph); // バッファは Flush で作られる(SRV は packet の収集時に push へ焼かれる)
				flushGraph.Compile();
				_device->WaitCpu(flushGraph.Execute());
			}
			ASSERT_NE(materials.BufferSrvIndex(), rhi::InvalidBindlessIndex);
			MeshMaterialBinding wpoBinding{ translucentBinding };
			wpoBinding.paramOffset = paramOffset;
			wpoBinding.usesVertexStage = true;
			wpoBinding.shadowReceiverMarkPipeline = _materialShaders->GetOrCreateShadowReceiverMark("shadow-receiver-wpo-test",
				_shaders->GetBytecode("Passes.MeshGBuffer", "VsMeshGBufferObjectOffsetTest"));
			ASSERT_TRUE(wpoBinding.shadowReceiverMarkPipeline.IsValid());
			MeshFeature wpoMeshes{ *_device };
			wpoMeshes.SetMaterialSystem(&materials);
			const MeshHandle wpoReceiver{ wpoMeshes.AcquireMesh(_resource, { wpoBinding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.8f, 0.8f, 1.0f }, Quaternion::Identity, Vector3f{ -1.0f, 0.0f, 1.5f })) };
			RenderView wpoView{};
			wpoView.SetDimensions(kRes, kRes);
			wpoView.SetViewTransforms(worldToView, viewToClip);
			wpoView.SetViewConstants(_device->GetGpuAddress(viewConstants));
			wpoView.SetDrawListMask(mask);
			wpoMeshes.CollectDrawPackets(wpoView);
			ASSERT_EQ(wpoView.GetDrawPacketCount(DrawListTags::ShadowReceiver), 1u);
			EXPECT_EQ(wpoView.GetDrawList(DrawListTags::ShadowReceiver)[0].state.pipeline, wpoBinding.shadowReceiverMarkPipeline)
				<< "WPO の半透明の packet が印の PSO を運んでいない";

			MeshFeature smallCasterMeshes{ *_device };
			const MeshHandle casterD{ smallCasterMeshes.AcquireMesh(_resource, { opaqueBinding },
				// z も 0.05 倍(境界球の半径は最大のスケールで決まる = z が 1 だと半径 0.7 で手前が 2 より前に出る)。plane z = 2.125 + 0.025。
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.05f, 0.05f, 0.05f }, Quaternion::Identity, Vector3f{ -1.0f, 0.0f, 2.125f })) };
			MeshletScene smallCasterScene{ *_device };
			smallCasterScene.Update(smallCasterMeshes);
			ReceiverReprojRun wpoRun{ run };
			wpoRun.casterScene = &smallCasterScene;
			wpoRun.forwardReceivers = wpoView.GetDrawList(DrawListTags::ShadowReceiver);
			std::vector<uint32_t> wpoMarked{};
			(void)RunReceiverReproj(wpoRun, kRes, kRes, &wpoMarked);
			EXPECT_EQ(wpoMarked, (std::vector<uint32_t>{ 0u })) << "WPO の変位後の面(z=2.25)で印していない(変位前の z=2 なら D は消える)";
			// 前提: 同じ面を共有の印 PSO(変位なし)で印すと D は消える = 上の一致は変位の分を見ている。
			MeshMaterialBinding noWpoBinding{ wpoBinding };
			noWpoBinding.shadowReceiverMarkPipeline = rhi::PipelineHandle{};
			MeshFeature noWpoMeshes{ *_device };
			noWpoMeshes.SetMaterialSystem(&materials);
			const MeshHandle noWpoReceiver{ noWpoMeshes.AcquireMesh(_resource, { noWpoBinding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.8f, 0.8f, 1.0f }, Quaternion::Identity, Vector3f{ -1.0f, 0.0f, 1.5f })) };
			RenderView noWpoView{};
			noWpoView.SetDimensions(kRes, kRes);
			noWpoView.SetViewTransforms(worldToView, viewToClip);
			noWpoView.SetViewConstants(_device->GetGpuAddress(viewConstants));
			noWpoView.SetDrawListMask(mask);
			noWpoMeshes.CollectDrawPackets(noWpoView);
			wpoRun.forwardReceivers = noWpoView.GetDrawList(DrawListTags::ShadowReceiver);
			std::vector<uint32_t> undisplacedMarked{};
			(void)RunReceiverReproj(wpoRun, kRes, kRes, &undisplacedMarked);
			EXPECT_TRUE(undisplacedMarked.empty()) << "前提: 変位前の面で印すと D は消えるはず";
			noWpoMeshes.ReleaseMesh(noWpoReceiver);
			smallCasterMeshes.ReleaseMesh(casterD);
			wpoMeshes.ReleaseMesh(wpoReceiver);
		}

		casterMeshes.ReleaseMesh(casterC);
		casterMeshes.ReleaseMesh(casterB);
		casterMeshes.ReleaseMesh(casterA);
		translucentMeshes.ReleaseMesh(translucentReceiver);
		receiverMeshes.ReleaseMesh(opaqueReceiver);
		_device->DestroyBuffer(viewConstants);
	}

	/**
	* 受光面を広げる半径の換算(影テクセル → 格子のテクセル)。影テクスチャは実解像度で作るので、2 冪でない解像度でも
	* ceil(届く距離 × 格子の一辺 / 実解像度)(切り上げた解像度で割ると足りなくなる = 1025 で 2 になる)。
	*/
	TEST(CascadedShadowReceiverGrid, DilationRadiusUsesActualShadowResolution)
	{
		EXPECT_EQ(CascadedShadowRenderer::ReceiverGridDimension(2048), 512u);
		EXPECT_EQ(CascadedShadowRenderer::ReceiverDilationRadius(2048, 5), 2u);  // 影テクセル 4 つ = 格子 1 → ceil(5 / 4)
		EXPECT_EQ(CascadedShadowRenderer::ReceiverGridDimension(1025), 512u);
		EXPECT_EQ(CascadedShadowRenderer::ReceiverDilationRadius(1025, 5), 3u);  // 格子 1 = 影テクセル 2.002 → ceil(2.497)
		EXPECT_EQ(CascadedShadowRenderer::ReceiverDilationRadius(1536, 5), 2u);  // 格子 512 → 1 = 3 影テクセル → ceil(1.67)
		EXPECT_EQ(CascadedShadowRenderer::ReceiverDilationRadius(64, 5), 5u);    // 格子 64 = 影と同じ大きさ
		EXPECT_EQ(CascadedShadowRenderer::ReceiverDilationRadius(2048, 0), 0u);  // 広げない
	}

	/**
	* **マルチコンテキスト一括カリング(AddMultiViewPasses)の等価性**: 複数ビューをステージ融合で回した
	* 結果(密可視リスト+counters)が、ビュー毎の AddPasses と**バイト一致**することを実 GPU で主張する。
	* 融合はバリア/パイプライン切替の削減だけで、カーネル・定数・決定的スロット・compaction は同一のはず。
	*/
	TEST_F(MeshletVisBufferGbvTest, MultiViewCullMatchesPerViewCull)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MultiViewCullQuad");
		_uploads->Flush();

		// 2 インスタンス(中心と右)。ビュー 0 = 両方入る広い窓 / ビュー 1 = 右だけ入る窓。
		MeshFeature meshes{ *_device };
		const MeshHandle center{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		const MeshHandle right{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 3.0f, 0.0f, 0.0f })) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };

		const auto makeView = [&](const float eyeX, const float radius)
		{
			const Matrix44f viewProj{ MakeOrthoStandardZ(radius, 10.0f)
				* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
					Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ eyeX, 0.0f, -5.0f }) };
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(viewProj, v.frustumPlanes);
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = 64.0f / (2.0f * radius);
			v.lodPixelThreshold = 0.0f;
			return v;
		};
		const MeshletCullViewParams views[2]{ makeView(0.0f, 8.0f), makeView(3.0f, 1.0f) };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		const MeshletCullOutputs ref0{ cull.AddPasses(graph, scene, views[0]) };
		const MeshletCullOutputs ref1{ cull.AddPasses(graph, scene, views[1]) };
		MeshletCullOutputs multi[2]{};
		cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ views, 2 }, multi);
		ASSERT_EQ(multi[0].capacity, capacity);

		// readback: [refList0 | refList1 | multiList0 | multiList1 | counters ×4(16B)]。
		const uint64_t listBytes{ static_cast<uint64_t>(capacity) * 8 };
		const uint64_t totalBytes{ listBytes * 4 + 16 * 4 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"MultiViewCullReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MultiViewCullReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGBufferReadAccess lists[4]{};
			RGBufferReadAccess counters[4]{};
		};
		graph.AddComputePass<CopyData>(u8"MultiViewCullCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				const RGBufferHandle lists[4]{ ref0.visibleList, ref1.visibleList, multi[0].visibleList, multi[1].visibleList };
				const RGBufferHandle counters[4]{ ref0.counters, ref1.counters, multi[0].counters, multi[1].counters };
				for (int i = 0; i < 4; ++i)
				{
					data.lists[i] = builder.Read(lists[i], rhi::PipelineAccess::CopySrc);
					data.counters[i] = builder.Read(counters[i], rhi::PipelineAccess::CopySrc);
				}
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, listBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				for (int i = 0; i < 4; ++i)
				{
					ctx.CopyBuffer(readback, listBytes * i, registry.GetBuffer(data.lists[i]), 0, listBytes);
					ctx.CopyBuffer(readback, listBytes * 4 + 16ull * i, registry.GetBuffer(data.counters[i]), 0, 16);
				}
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto* counters{ reinterpret_cast<const uint32_t*>(bytes + listBytes * 4) };
		// 前提確認: ビュー 0 = 2 インスタンス生存 / ビュー 1 = 1 インスタンスだけ(窓が右クアッドのみ)。
		EXPECT_EQ(counters[2], 2u) << "ビュー0(広窓)の生存クラスタ数";
		EXPECT_EQ(counters[4 + 2], 1u) << "ビュー1(狭窓)の生存クラスタ数";
		// 本題: マルチビュー融合の counters と密リストがビュー毎実行とバイト一致。
		// 密リストで有効なのは [0, 生存数) だけ(全域クリアはしない。MeshletRevision.md B1-a)なので、その範囲を比べる。
		EXPECT_EQ(0, std::memcmp(counters + 0, counters + 8, 16)) << "ビュー0 の counters が不一致";
		EXPECT_EQ(0, std::memcmp(counters + 4, counters + 12, 16)) << "ビュー1 の counters が不一致";
		const uint64_t liveBytes0{ (std::min)(uint64_t{ counters[2] } * 8, listBytes) };
		const uint64_t liveBytes1{ (std::min)(uint64_t{ counters[4 + 2] } * 8, listBytes) };
		EXPECT_EQ(0, std::memcmp(bytes + listBytes * 0, bytes + listBytes * 2, liveBytes0)) << "ビュー0 の可視リストが不一致";
		EXPECT_EQ(0, std::memcmp(bytes + listBytes * 1, bytes + listBytes * 3, liveBytes1)) << "ビュー1 の可視リストが不一致";

		meshes.ReleaseMesh(right);
		meshes.ReleaseMesh(center);
		_device->DestroyBuffer(readback);
	}

	/**
	* 影の寄与カリング(r.Shadow.Meshlet.MinContribution。CEDEC 2025 p.120 / Jansson 2024): 投影した境界球の直径が
	* minContributionPx(影テクセル)未満のものを描かない。
	* (1) インスタンス単位: 大きいクアッドと極小のクアッド → 0 なら両方、1 テクセルなら極小だけ消える(一括カリングも同じ)。
	* (2) クラスタ単位: インスタンス全体は閾値より大きく、各クラスタは閾値より小さいグリッド → インスタンスは残りクラスタは全部消える
	*     (インスタンス単位の判定だけでは消えない = クラスタ側の判定を確かめる)。
	*/
	TEST_F(MeshletVisBufferTest, ShadowCullDropsClustersBelowMinContribution)
	{
		constexpr float kOrthoRadius{ 8.0f };
		constexpr float kLodScale{ 64.0f / (2.0f * kOrthoRadius) }; // 影テクセル / world(64 テクセルの影マップ)
		const Matrix44f viewProj{ MakeOrthoStandardZ(kOrthoRadius, 10.0f)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };
		const auto makeView = [&](const float minContribution)
		{
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(viewProj, v.frustumPlanes);
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = kLodScale;
			v.lodPixelThreshold = 0.0f; // LOD0 を描く(切り口を固定して数を比べる)
			v.minContributionPx = minContribution;
			return v;
		};
		// counters の先頭 16B({可視インスタンス, 予約スロット, 生存クラスタ, -})を読む。multi = 一括カリングで回す。
		const auto runCull = [&](const MeshletScene& scene, const MeshletCullViewParams& view, const bool multi)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullOutputs out{};
			if (multi)
			{
				MeshletCullOutputs outs[1]{};
				cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ &view, 1 }, outs);
				out = outs[0];
			}
			else
			{
				out = cull.AddPasses(graph, scene, view);
			}
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MinContributionReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MinContributionReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess counters{};
			};
			graph.AddComputePass<CopyData>(u8"MinContributionCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(out.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			std::array<uint32_t, 4> counters{};
			std::memcpy(counters.data(), _device->GetMappedAddress(readback), 16);
			_device->DestroyBuffer(readback);
			return counters;
		};

		// (1) インスタンス単位: クアッド(直径 √2 = 5.7 テクセル)と 0.02 倍のクアッド(0.11 テクセル)。
		{
			RenderMeshData meshData{ MakeQuadMesh() };
			BuildMeshlets(meshData);
			_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MinContributionQuad");
			_uploads->Flush();
			MeshFeature meshes{ *_device };
			const MeshHandle big{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
			const MeshHandle tiny{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.02f, 0.02f, 0.02f }, Quaternion::Identity, Vector3f{ 3.0f, 0.0f, 0.0f })) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			const std::array<uint32_t, 4> off{ runCull(scene, makeView(0.0f), false) };
			EXPECT_EQ(off[0], 2u) << "前提: 寄与カリング無しなら 2 インスタンスとも可視";
			EXPECT_EQ(off[2], 2u);
			for (const bool multi : { false, true })
			{
				SCOPED_TRACE(multi ? "multi-view" : "per-view");
				const std::array<uint32_t, 4> on{ runCull(scene, makeView(1.0f), multi) };
				EXPECT_EQ(on[0], 1u) << "1 テクセル未満のインスタンスが残った";
				EXPECT_EQ(on[2], 1u);
			}
			// 透視のビューでは判定しない(光軸から外れた球の投影を距離の式で小さく見積もって落としすぎるため)。
			MeshletCullViewParams perspective{ makeView(1.0e6f) };
			perspective.orthoLod = false;
			perspective.cameraPos = Vector3f{ 0.0f, 0.0f, -5.0f };
			perspective.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			const std::array<uint32_t, 4> persp{ runCull(scene, perspective, false) };
			EXPECT_EQ(persp[2], 2u) << "透視のビューで寄与カリングが効いた(平行投影だけの契約)";
			meshes.ReleaseMesh(tiny);
			meshes.ReleaseMesh(big);
		}

		// (2) クラスタ単位: 6.4 × 6.4 の起伏グリッド(LOD0 は約 64 クラスタ)。閾値をクラスタの最大直径とインスタンスの間に置く。
		{
			RenderMeshData meshData{ MakeBumpyGrid(64) };
			// 三角形を 8×8 セルのタイル順に並べ替える(行の順のままだとクラスタがグリッドの端から端までの細長い帯になり、
			// クラスタの直径がインスタンスと変わらない)。1 タイル = 128 三角形 = 1 クラスタ。
			{
				const std::vector<uint32_t> rowOrder{ meshData.indices };
				meshData.indices.clear();
				for (uint32_t ty = 0; ty < 8; ++ty)
				{
					for (uint32_t tx = 0; tx < 8; ++tx)
					{
						for (uint32_t y = ty * 8; y < ty * 8 + 8; ++y)
						{
							for (uint32_t x = tx * 8; x < tx * 8 + 8; ++x)
							{
								const size_t cell{ (static_cast<size_t>(y) * 64 + x) * 6 };
								meshData.indices.insert(meshData.indices.end(), rowOrder.begin() + cell, rowOrder.begin() + cell + 6);
							}
						}
					}
				}
			}
			BuildMeshlets(meshData);
			ASSERT_FALSE(meshData.meshletLods.empty());
			const uint32_t lod0Count{ meshData.meshletLods.front().meshletCount };
			// 閾値はインスタンスの直径より小さく、クラスタの直径(影テクセル)の並びの最大の隙間の中央に置く(境界の丸めに左右されない)。
			// 期待値 = 直径が閾値以上のクラスタの数(残る)。
			const float instanceDiameterLowerBound{ (meshData.boundsMax.GetX() - meshData.boundsMin.GetX()) * kLodScale };
			std::vector<float> diameters{};
			for (uint32_t m = 0; m < lod0Count; ++m)
			{
				diameters.push_back(2.0f * meshData.meshlets[m].radius * kLodScale);
			}
			std::sort(diameters.begin(), diameters.end());
			float threshold{ 0.0f };
			float bestGap{ 0.0f };
			for (size_t i = 0; i + 1 < diameters.size(); ++i)
			{
				const float gap{ diameters[i + 1] - diameters[i] };
				if (diameters[i + 1] < instanceDiameterLowerBound && gap > bestGap)
				{
					bestGap = gap;
					threshold = 0.5f * (diameters[i] + diameters[i + 1]);
				}
			}
			const uint32_t expectedSurvivors{ static_cast<uint32_t>(std::count_if(diameters.begin(), diameters.end(),
				[&](const float d) { return d >= threshold; })) };
			ASSERT_GT(bestGap, 0.05f) << "前提: クラスタの直径に隙間が無い";
			ASSERT_LT(threshold, instanceDiameterLowerBound) << "前提: インスタンスは閾値より大きい";
			ASSERT_LT(expectedSurvivors, lod0Count) << "前提: 閾値未満のクラスタがある";
			_resource.Destroy(*_device); // (1) のクアッドの資源(上書きすると解放されない)
			_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MinContributionGrid");
			_uploads->Flush();
			MeshFeature meshes{ *_device };
			const MeshHandle grid{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			const std::array<uint32_t, 4> off{ runCull(scene, makeView(0.0f), false) };
			EXPECT_EQ(off[2], lod0Count) << "前提: 寄与カリング無しなら LOD0 のクラスタが全部残る";
			const std::array<uint32_t, 4> on{ runCull(scene, makeView(threshold), false) };
			EXPECT_EQ(on[0], 1u) << "インスタンスは閾値より大きいので残る";
			EXPECT_EQ(on[2], expectedSurvivors) << "閾値未満のクラスタが残った / 以上のクラスタが消えた(クラスタ単位の寄与カリング)";
			meshes.ReleaseMesh(grid);
		}
	}

	/**
	* 一括カリング(AddMultiViewPasses)の**ハイブリッド分類**(影の SW ラスタ。r.Shadow.Meshlet.SwRaster)がビュー毎の AddPasses と
	* バイト一致する: counters(32B。byte16 = HW 担当の数)・[HW][SW] に詰めた密リスト・HW / SW の起動引数。
	* ビュー 0 はしきい値を大きくして全部 SW、ビュー 1 は小さくして全部 HW(両方の区画の経路を通す)。
	*/
	TEST_F(MeshletVisBufferTest, MultiViewCullHybridMatchesPerViewCull)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MultiViewHybridQuad");
		_uploads->Flush();
		MeshFeature meshes{ *_device };
		const MeshHandle center{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		const MeshHandle right{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 3.0f, 0.0f, 0.0f })) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		const auto makeView = [&](const float threshold)
		{
			const Matrix44f viewProj{ MakeOrthoStandardZ(8.0f, 10.0f)
				* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
					Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(viewProj, v.frustumPlanes);
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = 64.0f / 16.0f;
			v.lodPixelThreshold = 0.0f;
			v.swPixelThreshold = threshold;
			return v;
		};
		MeshletCullViewParams views[2]{ makeView(1.0e9f), makeView(1.0e-3f) };
		views[0].swClustersPerGroup = kShadowSwClustersPerGroup; // 影の SW ラスタの起動(ceil(SW 担当 / 4))が一括カリングにも届く

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs refs[2]{ cull.AddPasses(graph, scene, views[0]), cull.AddPasses(graph, scene, views[1]) };
		MeshletCullOutputs multi[2]{};
		cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ views, 2 }, multi);
		for (uint32_t v = 0; v < 2; ++v)
		{
			ASSERT_TRUE(refs[v].hwDispatchArgs.IsValid() && refs[v].swDispatchArgs.IsValid());
			ASSERT_TRUE(multi[v].hwDispatchArgs.IsValid() && multi[v].swDispatchArgs.IsValid()) << "一括カリングが 2 区画の起動引数を出していない";
		}

		// readback: ビューごと・ref/multi ごとに [list(capacity×8) | counters 32 | hwArgs 16 | swArgs 16]
		const uint64_t listBytes{ static_cast<uint64_t>(capacity) * 8 };
		const uint64_t blockBytes{ listBytes + 32 + 16 + 16 };
		const uint64_t totalBytes{ blockBytes * 4 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MultiViewHybridReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MultiViewHybridReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData
		{
			RGBufferReadAccess lists[4]{};
			RGBufferReadAccess counters[4]{};
			RGBufferReadAccess hw[4]{};
			RGBufferReadAccess sw[4]{};
		};
		const MeshletCullOutputs* outs[4]{ &refs[0], &multi[0], &refs[1], &multi[1] };
		graph.AddComputePass<CopyData>(u8"MultiViewHybridCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (uint32_t i = 0; i < 4; ++i)
				{
					data.lists[i] = builder.Read(outs[i]->visibleList, rhi::PipelineAccess::CopySrc);
					data.counters[i] = builder.Read(outs[i]->counters, rhi::PipelineAccess::CopySrc);
					data.hw[i] = builder.Read(outs[i]->hwDispatchArgs, rhi::PipelineAccess::CopySrc);
					data.sw[i] = builder.Read(outs[i]->swDispatchArgs, rhi::PipelineAccess::CopySrc);
				}
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, listBytes, blockBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				for (uint32_t i = 0; i < 4; ++i)
				{
					const uint64_t base{ blockBytes * static_cast<uint64_t>(i) };
					ctx.CopyBuffer(readback, base, registry.GetBuffer(data.lists[i]), 0, listBytes);
					ctx.CopyBuffer(readback, base + listBytes, registry.GetBuffer(data.counters[i]), 0, 32);
					ctx.CopyBuffer(readback, base + listBytes + 32, registry.GetBuffer(data.hw[i]), 0, 16);
					ctx.CopyBuffer(readback, base + listBytes + 48, registry.GetBuffer(data.sw[i]), 0, 16);
				}
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		for (uint32_t v = 0; v < 2; ++v)
		{
			SCOPED_TRACE(v == 0 ? "view0 (all SW)" : "view1 (all HW)");
			const uint8_t* ref{ bytes + blockBytes * (v * 2) };
			const uint8_t* mv{ bytes + blockBytes * (v * 2 + 1) };
			const auto* refCounters{ reinterpret_cast<const uint32_t*>(ref + listBytes) };
			EXPECT_EQ(refCounters[2], 2u) << "前提: 2 クラスタが生存";
			EXPECT_EQ(refCounters[4], v == 0 ? 0u : 2u) << "前提: HW 担当の数(全部 SW / 全部 HW)";
			EXPECT_EQ(0, std::memcmp(ref + listBytes, mv + listBytes, 32)) << "counters(HW 担当の数を含む)が不一致";
			EXPECT_EQ(0, std::memcmp(ref + listBytes + 32, mv + listBytes + 32, 32)) << "HW / SW の起動引数が不一致";
			const auto* swArgs{ reinterpret_cast<const uint32_t*>(mv + listBytes + 48) };
			const uint32_t swCount{ refCounters[2] - refCounters[4] };
			const uint32_t perGroup{ views[v].swClustersPerGroup };
			EXPECT_EQ(swArgs[0], (swCount + perGroup - 1) / perGroup) << "SW 担当の起動のグループ数(1 グループ " << perGroup << " クラスタ)";
			EXPECT_EQ(swArgs[1], swCount == 0 ? 0u : 1u);
			const uint64_t liveBytes{ (std::min)(uint64_t{ refCounters[2] } * 8, listBytes) };
			EXPECT_EQ(0, std::memcmp(ref, mv, liveBytes)) << "[HW][SW] に詰めた可視リストが不一致";
		}
		meshes.ReleaseMesh(right);
		meshes.ReleaseMesh(center);
		_device->DestroyBuffer(readback);
	}

	/**
	* **async compute のカリングが実際に compute キューへ載る**ことの回帰網(r.Shadow.Meshlet.Async の中核)。
	* AsyncComputeScope 内の AddMultiViewPasses → 出力をシャドウ深度ラスタ(graphics)が消費、という本番と
	* 同じ形のグラフを Compile → ExportJson で「MeshletCullMulti パスの queue が Compute / ラスタが
	* Graphics」を主張し、さらに Full validation 下で Execute する(クロスキューの edge/handoff バリアが
	* 不正なら GBV が TearDown で落とす)。scope 無しだと Graphics に落ちる(= 静かな無効化)ので、
	* この主張が「async が黙って外れた」を検出する。
	*/
	TEST_F(MeshletVisBufferTest, AsyncScopePlacesMultiViewCullOnComputeQueue)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"AsyncCullQuad");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

		constexpr uint32_t kResolution{ 64 };
		constexpr float kOrthoRadius{ 2.0f };
		const Matrix44f lightViewProj{ MakeOrthoStandardZ(kOrthoRadius, 10.0f)
			* MakeLightView(Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -5.0f }) };
		MeshletCullViewParams cullView{};
		BuildMeshletShadowFrustumPlanes(lightViewProj, cullView.frustumPlanes);
		cullView.orthoLod = true;
		cullView.coneCullEnabled = false;
		cullView.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
		cullView.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		MeshletCullOutputs outputs[1]{};
		{
			const RenderGraph::AsyncComputeScope asyncScope{ graph, true };
			cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ &cullView, 1 }, outputs);
		}
		ASSERT_GT(outputs[0].capacity, 0u);

		// 消費側 = graphics のシャドウ深度ラスタ(本番と同じ compute→graphics の合流)。
		rhi::TextureDesc depthDesc{};
		depthDesc.width = kResolution;
		depthDesc.height = kResolution;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 1.0f;
		const RGTextureHandle shadowMap{ graph.CreateTexture(u8"AsyncCullShadowMap", depthDesc) };
		struct PassData { MeshletShadowDraw draw{}; };
		graph.AddRasterPass<PassData>(u8"AsyncCullShadowRaster",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				(void)builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
				data.draw = shadowPass.Declare(builder, scene, outputs[0]);
				builder.SideEffect(); // 出力未消費でもカリングされないように(本テストは配置の検証が主眼)
			},
			[&shadowPass, lightViewProj](const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				shadowPass.ExecuteDepth(registry, data.draw, ctx, lightViewProj);
			});

		graph.Compile();

		// ---- ExportJson → パス毎の queue を文字列で検証(RenderCoreTests のダンプ形式と同一)。
		//      ファイル IO は std::filesystem(RendererTests は FileSystem モジュール非依存)。 ----
		const Path outputDirectory{ PathOps::Combine(Paths::SavedDirectory(), u8"RendererTests") };
		const std::filesystem::path outputDirectoryStd{ std::u8string_view{ outputDirectory.c_str() } };
		std::error_code ec;
		std::filesystem::create_directories(outputDirectoryStd, ec);
		const Path jsonPath{ PathOps::Combine(outputDirectory, u8"async_cull_queue.json") };
		ASSERT_TRUE(graph.ExportJson(jsonPath.c_str()));
		std::string json;
		{
			std::ifstream file{ std::filesystem::path{ std::u8string_view{ jsonPath.c_str() } }, std::ios::binary };
			ASSERT_TRUE(file.is_open());
			json.assign(std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{});
		}
		const auto queueOfPass = [&json](const char* passName) -> std::string
		{
			const size_t at{ json.find(std::string{ "\"name\": \"" } + passName + "\"") };
			if (at == std::string::npos) { return "<pass not found>"; }
			const std::string key{ "\"queue\": \"" };
			const size_t q{ json.find(key, at) };
			if (q == std::string::npos) { return "<queue not found>"; }
			const size_t begin{ q + key.size() };
			return json.substr(begin, json.find('"', begin) - begin);
		};
		EXPECT_EQ(queueOfPass("MeshletCullMulti"), "Compute") << "AsyncComputeScope 内のカリングが compute キューに載っていない";
		EXPECT_EQ(queueOfPass("MeshletInstanceCullMulti"), "Compute");
		EXPECT_EQ(queueOfPass("MeshletCompactScatterMulti"), "Compute");
		EXPECT_EQ(queueOfPass("AsyncCullShadowRaster"), "Graphics");

		// 実行(Full validation): クロスキューの wait edge / handoff バリアが不正なら TearDown の GBV 検査で落ちる。
		_device->WaitCpu(graph.Execute());

		meshes.ReleaseMesh(handle);
	}

	/**
	* **MPH デバッグビュー(TriangleDensity / ClusterLod / RasterClass / Overdraw)**: 実ラスタ(overdraw 計上 ON)→
	* DebugViewPass を各モードで回し、クアッドの中心画素が「そのモードの意味のある色」になること・背景が暗い
	* ことを実 GPU で主張する。特に Overdraw は PS の InterlockedAdd カウンタが実際に 1 を刻んだ証拠
	* (0 なら背景色 = G>R の主張が落ちる)。
	*/
	TEST_F(MeshletVisBufferGbvTest, MphDebugViewsColorCoveredPixels)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MphDebugViewQuad");
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		RenderView view{};
		view.SetDimensions(64, 64);
		view.SetViewTransforms(worldToView, viewToClip);

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		MeshletCullViewParams cullView{};
		BuildMeshletFrustumPlanes(viewProj, cullView.frustumPlanes);
		cullView.cameraPos = CameraPositionFromWorldToView(worldToView);
		cullView.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		cullView.lodScale = 0.5f * 64.0f * m[5];
		cullView.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
		DebugViewPass debugView{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, cullView) };
		const VisBufferOutput hwVis{ hwRaster.AddPass(graph, 64, 64, scene, outputs, viewProj,
			/*useHybridClass=*/false, MaterialBufferRef{}, 0.0f, /*countOverdraw=*/true) };
		ASSERT_TRUE(hwVis.overdraw.IsValid());

		DebugViewInputs inputs{};
		inputs.visBuffer = hwVis.visBuffer;
		inputs.depth = hwVis.depth;
		inputs.meshletCounters = outputs.counters;
		inputs.meshletDispatchArgs = outputs.meshDispatchArgs;
		inputs.meshletVisibleList = outputs.visibleList;
		inputs.meshletSlotClass = outputs.slotClass; // 非 hybrid = 無効 → 全 HW 色
		inputs.overdraw = hwVis.overdraw;
		inputs.meshletInstancesSrv = scene.InstancesSrv();
		inputs.meshletMeshesSrv = scene.MeshesSrv();
		const DebugViewMode modes[4]{ DebugViewMode::TriangleDensity, DebugViewMode::ClusterLod,
			DebugViewMode::RasterClass, DebugViewMode::Overdraw };
		RGTextureHandle outputsTex[4]{};
		for (int i = 0; i < 4; ++i)
		{
			outputsTex[i] = debugView.AddPass(graph, inputs, 64, 64, modes[i], 1.0f, 0.1f, view);
		}

		// readback: B8G8R8A8 64x64 = 行 256B ぴったり × 4 モード。
		constexpr uint64_t kImageBytes{ 64ull * 256 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes * 4,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MphDebugViewReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MphDebugViewReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kImageBytes * 4, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { RGTextureSRV src[4]{}; };
		graph.AddComputePass<CopyData>(u8"MphDebugViewCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (int i = 0; i < 4; ++i) { data.src[i] = builder.Read(graph.CreateSRV(outputsTex[i]), rhi::PipelineAccess::CopySrc); }
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, t0 = outputsTex[0], t1 = outputsTex[1], t2 = outputsTex[2], t3 = outputsTex[3]](
				const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				const RGTextureHandle textures[4]{ t0, t1, t2, t3 };
				for (int i = 0; i < 4; ++i) { ctx.CopyTextureToBuffer(readback, kImageBytes * i, registry.GetTexture(textures[i]), 0, 0); }
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto pixel = [&](int mode, int x, int y) // B8G8R8A8 → {r,g,b}
		{
			const uint8_t* p{ bytes + kImageBytes * mode + (static_cast<size_t>(y) * 256 + static_cast<size_t>(x) * 4) };
			return std::array<int, 3>{ p[2], p[1], p[0] };
		};
		const auto isDarkBackground = [](const std::array<int, 3>& c) { return c[0] < 12 && c[1] < 12 && c[2] < 16; };
		const auto isNoVisBufferMagenta = [](const std::array<int, 3>& c) { return c[0] > 40 && c[1] < 8 && c[2] > 40; };

		for (int i = 0; i < 4; ++i)
		{
			const std::array<int, 3> center{ pixel(i, 32, 32) };
			const std::array<int, 3> corner{ pixel(i, 1, 1) };
			EXPECT_FALSE(isDarkBackground(center)) << "mode " << static_cast<int>(modes[i]) << " の中心画素が背景色(クアッドが復元されていない)";
			EXPECT_FALSE(isNoVisBufferMagenta(center)) << "mode " << static_cast<int>(modes[i]) << " が『VisBuffer 無し』のマゼンタ";
			EXPECT_TRUE(isDarkBackground(corner)) << "mode " << static_cast<int>(modes[i]) << " の背景画素が暗くない";
		}
		// ClusterLod: 単一クラスタ = root で lodError 0 → 白(LOD0)。
		EXPECT_GT(pixel(1, 32, 32)[0], 200) << "ClusterLod: LOD0(誤差 0)が白でない";
		// RasterClass: 非 hybrid → シアン(G,B 高・R 低)。
		{
			const std::array<int, 3> c{ pixel(2, 32, 32) };
			EXPECT_LT(c[0], c[1]) << "RasterClass: 非 hybrid が HW 色(シアン)でない";
			EXPECT_LT(c[0], c[2]);
		}
		// Overdraw: カウンタ 1 → 暗緑(G 支配)。カウンタが刻まれていなければ背景色 = 上の背景主張で落ちる。
		{
			const std::array<int, 3> c{ pixel(3, 32, 32) };
			EXPECT_GT(c[1], c[0] + 40) << "Overdraw: 1 回の画素が緑優勢でない(カウンタ未計上?)";
			EXPECT_GT(c[1], c[2] + 40);
		}

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(readback);
	}

	/**
	* **velocity の meshlet 対応**: レガシー velocity は depth EQUAL 前提でメッシュレット深度(DAG cut +
	* MS 変換)と一致しない(picking と同じ崩れ方)。MsMeshletVelocity は可視リストを VisBufferRaster と
	* 同じ変換式で再ラスタする = EQUAL が成立し、動いたインスタンスの UV 空間モーションが書かれることを
	* 実 GPU で主張する。さらに**静止フレーム(EndFrame 後)では 0 に戻る**(moved フラグの両側)。
	*/
	TEST_F(MeshletVisBufferTest, MeshletVelocityResolvesMovedInstance)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshletVelocityQuad");
		_uploads->Flush();

		// prev = x-0.1 → cur = 恒等(EndFrame が prev を確定し、SetTransform が今フレームの移動になる)。
		const Matrix44f prevTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -0.1f, 0.0f, 0.0f }) };
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, prevTransform) };
		meshes.EndFrame(); // prevTransform 追従 + prevValid=true
		meshes.SetTransform(handle, Matrix44f::Identity);
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

		// 実カメラ相当(既存テストと同じ姿勢)。ジッタ 0・prevViewProj = viewProj(カメラ静止)。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshletCullViewParams cullView{};
		BuildMeshletFrustumPlanes(viewProj, cullView.frustumPlanes);
		cullView.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		cullView.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
		cullView.lodScale = 0.5f * 64.0f;
		cullView.lodPixelThreshold = 0.0f;

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass raster{ *_device, *_shaders, *_psoCache };
		VelocityPass velocityPass{ *_device, *_shaders, *_psoCache };

		const auto renderVelocity = [&](const MeshletScene& velocityScene, float outVelocity[2])
		{
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, velocityScene, cullView) };
			ASSERT_GT(cullOutputs.capacity, 0u);
			const VisBufferOutput visBuffer{ raster.AddPass(graph, 64, 64, velocityScene, cullOutputs, viewProj) };

			// PerView(b1)を実機同様に transient で供給(ジッタ 0 = unjitter は no-op)。
			using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
			PerViewConstants perView{};
			perView.viewProj = viewProj;
			perView.invViewProj = viewProj.InverseFast();
			perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, -2.0f };
			perView.prevViewProj = viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
			RenderView view{};
			view.SetDimensions(64, 64);
			view.SetViewTransforms(worldToView, viewToClip);
			view.SetViewConstants(viewConstants.gpuAddress);

			MeshletVelocityDraw draw{};
			draw.scene = &velocityScene;
			draw.visibleList = cullOutputs.visibleList;
			draw.meshDispatchArgs = cullOutputs.meshDispatchArgs;
			draw.counters = cullOutputs.counters;
			draw.capacity = cullOutputs.capacity;
			const RGTextureHandle velocity{ velocityPass.AddPass(graph, visBuffer.depth,
				Span<const DrawPacket>{}, view, &draw) };

			constexpr uint64_t kVelocityBytes{ 64ull * 64 * 4 }; // RG16F = 4B/px、行 256B ぴったり
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kVelocityBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"MeshletVelocityReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MeshletVelocityReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kVelocityBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGTextureSRV velocity{};
			};
			graph.AddComputePass<CopyData>(u8"MeshletVelocityCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.velocity = builder.Read(graph.CreateSRV(velocity), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, velocity](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(velocity), 0, 0);
				});

			graph.Compile();
			_device->WaitCpu(graph.Execute());

			const auto halfToFloat = [](const uint16_t h) -> float
			{
				const uint32_t sign = (h & 0x8000u) << 16;
				const uint32_t exponent = (h >> 10) & 0x1F;
				const uint32_t mantissa = h & 0x3FF;
				uint32_t bits;
				if (exponent == 0)
				{
					bits = sign; // 非正規は 0 扱い(このテストの値域では十分)
				}
				else
				{
					bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
				}
				float value;
				std::memcpy(&value, &bits, sizeof(value));
				return value;
			};
			const auto* texels{ static_cast<const uint16_t*>(_device->GetMappedAddress(readback)) };
			const uint32_t center{ (32u * 64 + 32) * 2 };
			outVelocity[0] = halfToFloat(texels[center + 0]);
			outVelocity[1] = halfToFloat(texels[center + 1]);
			// 背景(左上)は常にクリア値 0。
			EXPECT_EQ(texels[0], 0u);
			EXPECT_EQ(texels[1], 0u);
			_device->DestroyBuffer(readback);
		};

		// ---- 移動フレーム: 期待値はシェーダと同じ式(ジッタ 0)。剛体並進+一定 z なので画面内一様。 ----
		{
			float velocity[2]{};
			renderVelocity(scene, velocity);
			const Vector4f curClip{ viewProj * Vector4f{ 0.0f, 0.0f, 0.5f, 1.0f } };
			const Vector4f prevClip{ viewProj * Vector4f{ -0.1f, 0.0f, 0.5f, 1.0f } };
			const float expectedX{ (curClip.GetX() / curClip.GetW() - prevClip.GetX() / prevClip.GetW()) * 0.5f };
			const float expectedY{ (curClip.GetY() / curClip.GetW() - prevClip.GetY() / prevClip.GetW()) * -0.5f };
			EXPECT_NE(velocity[0], 0.0f) << "動いたインスタンスの velocity が書かれていない(EQUAL 不成立?)";
			EXPECT_NEAR(velocity[0], expectedX, 3.0e-3f);
			EXPECT_NEAR(velocity[1], expectedY, 3.0e-3f);
		}

		// ---- 静止フレーム: EndFrame(prev=cur 追従)後は moved フラグが落ち、velocity は 0 に戻る。 ----
		{
			meshes.EndFrame();
			scene.Update(meshes);
			float velocity[2]{};
			renderVelocity(scene, velocity);
			EXPECT_EQ(velocity[0], 0.0f) << "静止インスタンスに velocity が出ている(moved フラグ判定漏れ)";
			EXPECT_EQ(velocity[1], 0.0f);
		}

		meshes.ReleaseMesh(handle);
	}

	/**
	* **永続 GPU シーンの差分更新**: MeshletScene はフレーム毎全再構築ではなく、Acquire/Release/SetTransform の
	* 差分だけを DEFAULT ヒープ常駐バッファへ流す。ここでは (1) 解放後の**穴**がシェーダの空きスロット
	* ガード(totalMeshletCount==0)で確実にカリングされる (2) 解放スロットが次の Acquire で**再利用**され
	* high water が伸びない (3) capacity(予約数合計)の簿記が増減に追従する、を counters の実 GPU readback
	* (byte8 = 詰め後の生存クラスタ数)で主張する。穴が誤って描かれると全ゼロレコード(SRV=0)の
	* garbage 読みになるので、このテストは穴ガードの回帰網でもある。
	*/
	TEST_F(MeshletVisBufferTest, MeshletScenePersistsSlotsAcrossChanges)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"PersistentSceneQuad");
		_uploads->Flush();
		const uint32_t meshletsPerInstance{ static_cast<uint32_t>(meshData.meshlets.size()) };
		ASSERT_GT(meshletsPerInstance, 0u);

		MeshFeature meshes{ *_device };
		MeshletScene scene{ *_device };

		// 既存テストと同じ実カメラ姿勢(全インスタンスがフラスタム内)。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f)
			* cameraToWorld.InverseFast() };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };

		// 1 回のカリングを回して「詰め後の生存クラスタ数(counters byte8)」を返す。
		const auto runCullSurvivors = [&]() -> uint32_t
		{
			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanes(viewProj, cullView.frustumPlanes);
			cullView.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
			cullView.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			cullView.coneCullEnabled = false; // 幾何の向きに依存させない(スロット簿記のテストなので)
			cullView.lodScale = 0.5f * 64.0f;
			cullView.lodPixelThreshold = 0.0f;

			RenderGraph graph{ *_device, *_pool };
			scene.Update(meshes); // 差分適用(冪等)
			const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, scene, cullView) }; // 内部で FlushUploads
			if (cullOutputs.capacity == 0)
			{
				return 0;
			}

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"PersistentSceneReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PersistentSceneReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 16,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess counters{};
			};
			graph.AddComputePass<CopyData>(u8"PersistentSceneCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(cullOutputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
				});

			graph.Compile();
			_device->WaitCpu(graph.Execute());
			uint32_t survivors{ 0 };
			std::memcpy(&survivors, static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) + 8, 4);
			_device->DestroyBuffer(readback);
			return survivors;
		};

		const auto makeTransform = [](float x)
		{
			return Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.5f, 0.5f, 1.0f }, Quaternion::Identity, Vector3f{ x, 0.0f, 0.0f });
		};

		// ---- (1) A, B を追加 → 2 インスタンスぶん生存。 ----
		const MeshHandle a{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, makeTransform(-0.6f)) };
		const MeshHandle b{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, makeTransform(0.0f)) };
		scene.Update(meshes);
		EXPECT_EQ(scene.InstanceCount(), 2u);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 2u * meshletsPerInstance);
		EXPECT_EQ(runCullSurvivors(), 2u * meshletsPerInstance);

		// ---- (2) A を解放 → 穴はシェーダガードでカリングされ、capacity も減る。 ----
		meshes.ReleaseMesh(a);
		scene.Update(meshes);
		EXPECT_EQ(scene.InstanceCount(), 2u) << "解放は high water を縮めない(穴になる)";
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 1u * meshletsPerInstance);
		EXPECT_EQ(runCullSurvivors(), 1u * meshletsPerInstance) << "穴が描かれている(空きスロットガード漏れ)";

		// ---- (3) C を追加 → A のスロットが再利用され high water が伸びない。 ----
		const MeshHandle c{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, makeTransform(0.6f)) };
		scene.Update(meshes);
		EXPECT_EQ(scene.InstanceCount(), 2u) << "解放スロットが再利用されていない(フリーリスト漏れ)";
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 2u * meshletsPerInstance);
		EXPECT_EQ(runCullSurvivors(), 2u * meshletsPerInstance);

		meshes.ReleaseMesh(b);
		meshes.ReleaseMesh(c);
	}

	/**
	* メッシュレコードの表(MaterialObjectContext.md §3.1 M1): 同じメッシュのインスタンスは 1 つの記録を共有し、頂点差し替えの
	* インスタンスは専用の記録を持つ。参照が無くなった記録は返され、番号は再利用される。記録の中身はメッシュの値
	* (AABB は未変形メッシュ・差し替えの SRV と球は専用の記録だけ)。
	*/
	TEST_F(MeshletVisBufferTest, MeshRecordTableSharesPerMeshAndOwnsOverrides)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshTableQuadA");
		StaticMeshRenderResource other{ StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshTableQuadB") };
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		MeshletScene scene{ *_device };

		// GPU の表(インスタンス・メッシュ)を読み戻し、CPU ミラーと 1 バイトずつ一致することを見る(アップロードの取りこぼしの網)。
		const auto expectGpuMatchesMirror = [&]()
		{
			RenderGraph graph{ *_device, *_pool };
			scene.FlushUploads(graph);
			const uint64_t instanceBytes{ static_cast<uint64_t>(scene.InstanceCount()) * sizeof(MeshletInstanceGpu) };
			const uint64_t meshBytes{ 8u * sizeof(MeshletMeshGpu) }; // テストは 8 件未満しか使わない
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = instanceBytes + meshBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MeshTableReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MeshTableReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = instanceBytes + meshBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess instances{};
				RGBufferReadAccess meshesTable{};
			};
			graph.AddComputePass<CopyData>(u8"MeshTableCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
					data.meshesTable = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, instanceBytes, meshBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), 0, instanceBytes);
					ctx.CopyBuffer(readback, instanceBytes, registry.GetBuffer(data.meshesTable), 0, meshBytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const uint8_t* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t slot = 0; slot < scene.InstanceCount(); ++slot)
			{
				MeshletInstanceGpu gpu{};
				std::memcpy(&gpu, bytes + slot * sizeof(MeshletInstanceGpu), sizeof(gpu));
				// インスタンス自体(meshIndex を含む)が CPU ミラーと一致 = 各ハンドルで確かめた番号が GPU にも届いている。
				EXPECT_EQ(std::memcmp(&gpu, &scene.InstanceRecordAt(slot), sizeof(gpu)), 0) << "スロット " << slot << " のインスタンスがミラーと違う";
				ASSERT_LT(gpu.meshIndex, 8u) << "読み戻した範囲の外の番号";
				const MeshletMeshGpu& mirror{ scene.MeshRecord(gpu.meshIndex) };
				MeshletMeshGpu gpuMesh{};
				std::memcpy(&gpuMesh, bytes + instanceBytes + gpu.meshIndex * sizeof(MeshletMeshGpu), sizeof(gpuMesh));
				EXPECT_EQ(std::memcmp(&gpuMesh, &mirror, sizeof(gpuMesh)), 0) << "スロット " << slot << " の指す GPU の記録がミラーと違う";
			}
			_device->DestroyBuffer(readback);
		};
		const auto meshIndexOf = [&](const MeshHandle handle) -> uint32_t
		{
			const MeshletInstanceGpu* record{ scene.FindInstanceRecord(handle) };
			EXPECT_NE(record, nullptr);
			return record != nullptr ? record->meshIndex : 0u;
		};

		const MeshHandle a{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		const MeshHandle b{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 1u) << "同じメッシュの 2 インスタンスは記録を共有する";
		const uint32_t shared{ meshIndexOf(a) };
		EXPECT_NE(shared, 0u);
		EXPECT_EQ(meshIndexOf(b), shared);
		EXPECT_EQ(scene.MeshRecord(shared).vertexBufferSrv, _resource.VertexSrv());

		const MeshHandle c{ meshes.AcquireMesh(other, { MakeDefaultBinding() }, Matrix44f::Identity) };
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 2u);
		EXPECT_NE(meshIndexOf(c), shared);
		EXPECT_EQ(scene.MeshRecord(meshIndexOf(c)).vertexBufferSrv, other.VertexSrv());

		// 頂点差し替え(地形・海のノードと同じ API)= 専用の記録。SRV と球は差し替え側、AABB はメッシュのまま。
		const float overrideBounds[4]{ 1.0f, 2.0f, 3.0f, 9.0f };
		const uint32_t overrideSrv{ other.VertexSrv() };
		meshes.SetVertexBufferOverride(b, overrideSrv, overrideBounds);
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 3u) << "差し替えのインスタンスは専用の記録を持つ";
		const uint32_t owned{ meshIndexOf(b) };
		EXPECT_NE(owned, shared) << "差し替えたインスタンスが共有の記録を指したまま";
		EXPECT_EQ(meshIndexOf(a), shared) << "差し替えていないインスタンスまで付け替わった";
		{
			const MeshletMeshGpu& record{ scene.MeshRecord(owned) };
			EXPECT_EQ(record.vertexBufferSrv, overrideSrv);
			EXPECT_EQ(record.boundsCenterRadius[0], 1.0f);
			EXPECT_EQ(record.boundsCenterRadius[3], 9.0f);
			EXPECT_NEAR(record.aabbExtent[0], 0.5f, 1e-6f) << "AABB は未変形メッシュ(クアッドは ±0.5)";
			EXPECT_EQ(record.totalMeshletCount, _resource.MeshletCount());
		}
		expectGpuMatchesMirror();

		// 差し替えを外す → 共有へ戻り、専用の記録は返る。
		meshes.SetVertexBufferOverride(b, 0u, nullptr);
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 2u);
		EXPECT_EQ(meshIndexOf(b), shared);
		EXPECT_EQ(scene.MeshRecord(owned).totalMeshletCount, 0u) << "返した記録が全ゼロに戻っていない";

		// 同じアドレスでメッシュを作り直す(Serial が変わる)。c は古い記録を指したまま SetMesh で通知される
		// → 共有の引き先が新しい記録へ移り、c も付け替わる(古い SRV を読まない)。古い記録は参照 0 で返る。
		const uint32_t beforeRebuild{ meshIndexOf(c) };
		_device->WaitIdle();
		other.Destroy(*_device);
		other = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"MeshTableQuadB2");
		_uploads->Flush();
		// MeshFeature はポインタ同値の SetMesh を無視する(資源は不変型)ので、結線も変えて差分通知を起こす
		// (アドレスの再利用で同じポインタに別の世代が来た場合の守り = Serial の照合を通す)。
		MeshMaterialBinding rebound{ MakeDefaultBinding() };
		rebound.paramOffset = 32;
		meshes.SetMesh(c, other, { rebound });
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 2u) << "古い世代の記録が返っていない";
		EXPECT_NE(meshIndexOf(c), beforeRebuild) << "作り直したメッシュが古い世代の記録を使い続けている";
		EXPECT_EQ(scene.MeshRecord(meshIndexOf(c)).vertexBufferSrv, other.VertexSrv()) << "作り直したメッシュの SRV を読んでいない";
		const MeshHandle d{ meshes.AcquireMesh(other, { MakeDefaultBinding() }, Matrix44f::Identity) };
		scene.Update(meshes);
		EXPECT_EQ(meshIndexOf(d), meshIndexOf(c)) << "新しい世代の記録が共有されていない";
		expectGpuMatchesMirror();

		// 全部外すと 0。
		meshes.ReleaseMesh(a);
		meshes.ReleaseMesh(b);
		meshes.ReleaseMesh(c);
		meshes.ReleaseMesh(d);
		scene.Update(meshes);
		EXPECT_EQ(scene.LiveMeshRecordCount(), 0u);
		other.Destroy(*_device);
	}

	/**
	* **render-once 二相(Phase B)の deferred cull**。相1 で prev HZB に隠れたクラスタは deferredList へ退避し、
	* 相2(AddDeferredCullPass)が hzb1(相1 で描かれず = far)で再判定して visibleList2 へ復活させる。
	* オクルーダが消えた disocclusion で、退避 → 復活が成立することを実 GPU で主張する(各クラスタ 1 回描き)。
	*/
	TEST_F(MeshletVisBufferTest, RenderOnceDeferredCullRevivesDisoccludedInstance)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"RenderOnceQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		const Matrix44f occluderTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const Matrix44f behindTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 4.0f }) };

		const auto makeCullView = [&](RGTextureHandle hzb, uint16_t levels)
		{
			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = 0.0f;
			v.prevViewProj = viewProj;
			v.hzb = hzb;
			v.hzbWidth = HzbPass::HalfDimension(64);
			v.hzbHeight = HzbPass::HalfDimension(64);
			v.hzbMipCount = levels;
			v.occlusionEnabled = true;
			v.occlusionMinHzbTexels = 4;
			return v;
		};

		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, occluderTransform) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);

		MeshFeature meshes{ *_device };
		const MeshHandle back{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, behindTransform) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
		HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };

		// prev HZB: オクルーダを描いて生成(= 前フレームにオクルーダが居た)。
		MeshletCullViewParams occView{};
		BuildMeshletFrustumPlanes(viewProj, occView.frustumPlanes);
		occView.cameraPos = CameraPositionFromWorldToView(worldToView);
		occView.viewForward = CameraForwardFromWorldToView(worldToView);
		{ float m[16]; std::memcpy(m, &viewToClip, sizeof(m)); occView.lodScale = 0.5f * 64.0f * m[5]; }
		occView.lodPixelThreshold = 0.0f;
		const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, occView) };
		const VisBufferOutput occVis{ visBuffer.AddPass(graph, 64, 64, occScene, occCull, viewProj) };
		const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, 64, 64) };

		// 相1: twoPhaseDeferred カリング(prev HZB)。奥は occluded → deferredList へ退避(visibleList は空)。
		MeshletCullViewParams phase1View{ makeCullView(prevHzb.texture, prevHzb.mipLevels) };
		phase1View.twoPhaseDeferred = true;
		const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
		const VisBufferOutput vis1{ visBuffer.AddPass(graph, 64, 64, scene, cull1, viewProj) }; // 空(奥は退避)→ far
		const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, 64, 64) };

		// 相2: deferred を hzb1(far)で再判定 → 復活 → revivedList(+密リストへ追記詰め)。
		MeshletCullViewParams hzb1View{ makeCullView(hzb1.texture, hzb1.mipLevels) };
		const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1, hzb1View) };
		ASSERT_TRUE(deferredOut.revivedList.IsValid());
		const RGBufferHandle visibleList2{ deferredOut.revivedList };

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = static_cast<uint64_t>(capacity) * 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RenderOnceReadback" }) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"RenderOnceReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(capacity) * 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct RoData { RGBufferReadAccess v2{}; RGBufferReadAccess deferred{}; };
		graph.AddComputePass<RoData>(u8"RenderOnceCopy",
			[&](ComputePassBuilder& builder, RoData& data)
			{
				data.v2 = builder.Read(visibleList2, rhi::PipelineAccess::CopySrc);
				data.deferred = builder.Read(cull1.deferredList, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, capacity](const RenderGraphRegistry& registry, const RoData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.v2), 0, static_cast<uint64_t>(capacity) * 8);
				ctx.CopyBuffer(readback, static_cast<uint64_t>(capacity) * 8, registry.GetBuffer(data.deferred), 0, static_cast<uint64_t>(capacity) * 8);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		const auto* list{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
		uint32_t revived{ 0 };
		uint32_t deferredCount{ 0 };
		for (uint32_t s = 0; s < capacity; ++s)
		{
			if (list[s * 2 + 1] != 0xFFFFFFFFu) { ++revived; }
			if (list[(capacity + s) * 2 + 1] != 0xFFFFFFFFu) { ++deferredCount; }
		}
		EXPECT_EQ(deferredCount, 1u) << "相1 が奥クラスタを deferredList へ退避していない(occlusion か deferred 書き込み)";
		EXPECT_EQ(revived, 1u) << "相2 の deferred cull が disoccluded な奥クラスタを復活させていない";

		meshes.ReleaseMesh(back);
		occMeshes.ReleaseMesh(occ);
		_device->DestroyBuffer(readback);
	}

	/**
	* **クラスタ LOD DAG cut**(Stage B の核心)。起伏グリッド(DAG が複数段に育つ)を per-cluster cut で描き、
	* **誤差閾値を上げると cut のクラスタ数が減る**(= 粗い LOD が選ばれる)ことを実 GPU で主張する。
	* 可視リストの非空スロット数 = cut のクラスタ数。閾値小(細)> 閾値大(粗)、かつ両方 >0(有効被覆)。
	*/
	TEST_F(MeshletVisBufferTest, ClusterDagCutSelectsCoarserLodAtHigherThreshold)
	{
		RenderMeshData meshData{ MakeBumpyGrid(48) };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshletCullInfo.size(), meshData.meshlets.size());
		ASSERT_GT(meshData.meshlets.size(), meshData.meshletLods[0].meshletCount); // DAG の粗レベルがある
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"DagBumpyGrid");
		ASSERT_TRUE(_resource.HasClusterDag());
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_EQ(capacity, meshData.meshlets.size()); // DAG は全クラスタを予約

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };

		// 閾値 threshold で cull → 生存数(counters[8])と密リストを readback → cut のクラスタ数を返す。
		// 密リストは [0, 生存数) だけが有効(その先は全域クリアしないので前のグラフの値が残りうる。MeshletRevision.md B1-a)。
		const auto countCut = [&](const float threshold) -> uint32_t
		{
			MeshletCullViewParams view{};
			BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
			view.cameraPos = CameraPositionFromWorldToView(worldToView);
			view.viewForward = CameraForwardFromWorldToView(worldToView);
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			view.lodScale = 0.5f * 64.0f * m[5];
			view.lodPixelThreshold = threshold;

			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const uint64_t listBytes{ static_cast<uint64_t>(capacity) * 8 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = listBytes + 16,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"DagCutReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"DagCutReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = listBytes + 16,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CutCopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; };
			graph.AddComputePass<CutCopyData>(u8"DagCutCopy",
				[&](ComputePassBuilder& builder, CutCopyData& data)
				{
					data.list = builder.Read(outputs.visibleList, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes](const RenderGraphRegistry& registry, const CutCopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, listBytes);
					ctx.CopyBuffer(readback, listBytes, registry.GetBuffer(data.counters), 0, 16);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());

			const auto* list{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			const uint32_t live{ list[capacity * 2 + 2] }; // counters[8] = 生存クラスタ数
			EXPECT_LE(live, capacity);
			uint32_t nonEmpty{ 0 };
			for (uint32_t s = 0; s < (std::min)(live, capacity); ++s)
			{
				if (list[s * 2 + 1] != 0xFFFFFFFFu) // meshletIndex 側の空きマーカー
				{
					++nonEmpty;
				}
			}
			EXPECT_EQ(nonEmpty, live) << "密リストの [0, 生存数) に空きが混ざっている";
			_device->DestroyBuffer(readback);
			return live;
		};

		const uint32_t fine{ countCut(0.5f) };    // 閾値小 = 細かい LOD
		const uint32_t coarse{ countCut(30.0f) }; // 閾値大 = 粗い LOD
		EXPECT_GT(fine, 0u) << "細 LOD の cut が空";
		EXPECT_GT(coarse, 0u) << "粗 LOD の cut が空(有効被覆でない)";
		EXPECT_LT(coarse, fine)
			<< "閾値を上げても cut のクラスタ数が減らない(DAG cut が LOD を選べていない) fine="
			<< fine << " coarse=" << coarse;

		meshes.ReleaseMesh(handle);
	}

	TEST_F(MeshletVisBufferTest, SceneCapacityUsesLargestLodRange)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		ASSERT_EQ(meshData.meshletLods.size(), 1u);

		const StaticMeshMeshlet source{ meshData.meshlets.front() };
		meshData.meshlets.push_back(source);
		meshData.meshlets.push_back(source);
		meshData.meshletLods = {
			StaticMeshMeshletLod{ .meshletOffset = 0, .meshletCount = 1, .error = 0.0f },
			StaticMeshMeshletLod{ .meshletOffset = 1, .meshletCount = 2, .error = 1.0f },
		};

		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferCapacityLod");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		EXPECT_EQ(scene.InstanceCount(), 1u);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 2u);

		meshes.ReleaseMesh(handle);
	}

	/**
	* G-Buffer3(Docs/Design/GBufferEmissiveAoUnlit.md §3): 両方の書き手(ラスタの G-Buffer PS / VisBuffer リゾルブ CS)が
	* エミッシブ・マテリアル AO を 4 枚目(RGBA16F)へ、Unlit の印 224 を baseColor.a へ書く。既定マテリアル = 255・エミッシブ 0・AO 1、
	* Unlit は AO を返しても 1(遮蔽の概念が無い)。テスト材は ZnShaders.Scene.GBufferTestMaterials(パラメータを読まない)。
	*/
	TEST_F(MeshletVisBufferGbvTest, GBufferEmissiveAoAndUnlitEncodedByBothWriters)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"GBufferEmissiveQuad");
		_uploads->Flush();

		// PerspectiveViewCullsAndResolvesGolden と同じ実カメラ(z=0.5 のクアッドが画面中心を覆う)。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		const Vector3f cameraPos{ 0.0f, 0.0f, -2.0f };

		(void)MakeDefaultBinding(); // _materialShaders を作る
		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"GBufferEmissiveMaterial" }) };
		GpuMaterial defaultMaterial{};
		std::memcpy(_device->GetMappedAddress(materialParams), &defaultMaterial, sizeof(defaultMaterial));

		struct Probe
		{
			uint8_t baseColorAlpha{ 0 };
			float emissive[4]{};
			float backgroundAo{ 0.0f }; // 何も描かれない隅(2,2)の G-Buffer3 a = クリア値(AO 1)
		};
		const auto halfToFloat = [](const uint16_t h) -> float
		{
			const uint32_t sign{ static_cast<uint32_t>(h & 0x8000u) << 16 };
			const uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1Fu) };
			const uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FFu) };
			// テストの値は正規化数だけ(0 と 2 冪の分数)。0 は符号と 0 のまま。
			const uint32_t bits{ exponent == 0 ? sign : (sign | ((exponent + 112u) << 23) | (mantissa << 13)) };
			float value{ 0.0f };
			std::memcpy(&value, &bits, sizeof(value));
			return value;
		};
		// 画面中心の baseColor.a と G-Buffer3 を読み戻す(row pitch: BGRA8 = 256B / RGBA16F = 512B)。
		const auto readCenter = [&](RenderGraph& graph, const GBufferOutput& gbuffer) -> Probe
		{
			constexpr uint32_t kBasePitch{ 256 };
			constexpr uint32_t kEmissivePitch{ 512 };
			const rhi::BufferHandle baseReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * kBasePitch,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"GBufferEmissiveBaseReadback" }) };
			const rhi::BufferHandle emissiveReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * kEmissivePitch,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"GBufferEmissiveReadback" }) };
			const RGBufferHandle baseHandle{ graph.ImportBuffer(u8"GBufferEmissiveBaseReadback", baseReadback,
				rhi::BufferDesc{ .sizeInBytes = 64 * kBasePitch, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			const RGBufferHandle emissiveHandle{ graph.ImportBuffer(u8"GBufferEmissiveReadback", emissiveReadback,
				rhi::BufferDesc{ .sizeInBytes = 64 * kEmissivePitch, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyPassData
			{
				RGTextureSRV baseColor{};
				RGTextureSRV emissive{};
			};
			graph.AddComputePass<CopyPassData>(u8"GBufferEmissiveCopy",
				[&](ComputePassBuilder& builder, CopyPassData& data)
				{
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
					data.emissive = builder.Read(graph.CreateSRV(gbuffer.emissive), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(baseHandle, rhi::PipelineAccess::CopyDst);
					(void)builder.Write(emissiveHandle, rhi::PipelineAccess::CopyDst);
				},
				[baseReadback, emissiveReadback, baseTexture = gbuffer.baseColor, emissiveTexture = gbuffer.emissive](
					const RenderGraphRegistry& registry, const CopyPassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(baseReadback, 0, registry.GetTexture(baseTexture), 0, 0);
					ctx.CopyTextureToBuffer(emissiveReadback, 0, registry.GetTexture(emissiveTexture), 0, 0);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());

			Probe probe{};
			const uint8_t* base{ static_cast<const uint8_t*>(_device->GetMappedAddress(baseReadback)) };
			probe.baseColorAlpha = base[32 * kBasePitch + 32 * 4 + 3];
			const uint8_t* emissiveRows{ static_cast<const uint8_t*>(_device->GetMappedAddress(emissiveReadback)) };
			uint16_t halves[4]{};
			std::memcpy(halves, emissiveRows + 32 * kEmissivePitch + 32 * 8, sizeof(halves));
			for (uint32_t i = 0; i < 4; ++i)
			{
				probe.emissive[i] = halfToFloat(halves[i]);
			}
			std::memcpy(halves, emissiveRows + 2 * kEmissivePitch + 2 * 8, sizeof(halves));
			probe.backgroundAo = halfToFloat(halves[3]);
			_device->DestroyBuffer(baseReadback);
			_device->DestroyBuffer(emissiveReadback);
			return probe;
		};

		// VisBuffer リゾルブ(compute)。
		// exposureStateSrvPlusOne / manualExposure: マテリアルの Exposure ノードへ渡す露出(0 = 無し / 0 = 1)。
		const auto renderResolve = [&](const rhi::PipelineHandle resolvePipeline, const Matrix44f& model = Matrix44f::Identity,
			const uint32_t seed = 0, const uint32_t exposureStateSrvPlusOne = 0, const float manualExposure = 0.0f) -> Probe
		{
			MeshMaterialBinding binding{ MakeDefaultBinding() };
			binding.resolvePipeline = resolvePipeline;
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, model) };
			if (seed != 0) { meshes.SetInstanceRandomSeed(handle, seed); }
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanes(viewProj, cullView.frustumPlanes);
			cullView.cameraPos = cameraPos;
			cullView.viewForward = CameraForwardFromWorldToView(worldToView);
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, cullView) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };
			const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis, viewProj, cameraPos,
				MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }, 0.0f,
				VisBufferResolveExposure{ exposureStateSrvPlusOne, manualExposure }) };
			const Probe probe{ readCenter(graph, gbuffer) };
			meshes.ReleaseMesh(handle);
			return probe;
		};

		// ラスタの G-Buffer PS(レガシー経路。MeshFeature の GBuffer リスト → AddGBufferPass)。
		// materials: 頂点段がパラメータを読むテスト材(WPO)用。つなぐとグラフの先頭で Flush する。
		const auto renderRaster = [&](const rhi::PipelineHandle pipeline, const Matrix44f& model = Matrix44f::Identity,
			MaterialSystem* materials = nullptr, const uint32_t paramOffset = 0, const uint32_t seed = 0,
			const uint32_t exposureStateSrvPlusOne = 0, const float manualExposure = 0.0f) -> Probe
		{
			MeshMaterialBinding binding{ MakeDefaultBinding() };
			binding.pipeline = pipeline;
			binding.paramOffset = paramOffset;
			MeshFeature meshes{ *_device };
			meshes.SetMaterialSystem(materials);
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, model) };
			if (seed != 0) { meshes.SetInstanceRandomSeed(handle, seed); }
			using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
			PerViewConstants perView{};
			perView.viewProj = viewProj;
			perView.invViewProj = viewProj.InverseFast();
			perView.cameraWorldPos = cameraPos;
			perView.prevViewProj = viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			perView.exposureStateSrvPlusOne = exposureStateSrvPlusOne;
			perView.manualExposure = manualExposure;
			const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
			RenderView view{};
			view.SetDimensions(64, 64);
			view.SetViewTransforms(worldToView, viewToClip);
			view.SetViewConstants(viewConstants.gpuAddress);
			DrawListMask mask{};
			mask.Set(DrawListTags::GBuffer);
			view.SetDrawListMask(mask);
			// マテリアルバッファは Flush で作られ、SRV は描画パケットを集める時点で push 定数へ焼かれる = Flush が先。
			RenderGraph graph{ *_device, *_pool };
			if (materials != nullptr)
			{
				materials->Flush(graph);
				EXPECT_NE(materials->BufferSrvIndex(), rhi::InvalidBindlessIndex);
			}
			meshes.CollectDrawPackets(view);
			EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::GBuffer), 1u);
			const GBufferOutput gbuffer{ AddGBufferPass(graph, 64, 64, view.GetDrawList(DrawListTags::GBuffer)) };
			const Probe probe{ readCenter(graph, gbuffer) };
			meshes.ReleaseMesh(handle);
			return probe;
		};

		const auto expectProbe = [](const Probe& probe, const uint8_t alpha, const float r, const float g, const float b,
			const float ao)
		{
			EXPECT_EQ(probe.baseColorAlpha, alpha) << "baseColor.a(シェーディングモデルの印)";
			EXPECT_FLOAT_EQ(probe.emissive[0], r);
			EXPECT_FLOAT_EQ(probe.emissive[1], g);
			EXPECT_FLOAT_EQ(probe.emissive[2], b);
			EXPECT_FLOAT_EQ(probe.emissive[3], ao) << "G-Buffer3 a = マテリアル AO";
			EXPECT_FLOAT_EQ(probe.backgroundAo, 1.0f) << "G-Buffer3 のクリア値は AO 1(UseColorTarget に明示しないと 0 になる)";
		};
		const auto resolvePso = [&](const char* entry)
		{
			return _materialShaders->GetOrCreate(std::string{ "gbuffer-emissive-test-cs-" } + entry,
				_shaders->GetBytecode("Passes.VisBufferResolve", entry), MaterialVertexPath::VisBufferResolve);
		};
		const auto rasterPso = [&](const char* entry)
		{
			return _materialShaders->GetOrCreate(std::string{ "gbuffer-emissive-test-ps-" } + entry,
				_shaders->GetBytecode("Passes.MeshGBuffer", entry), MaterialVertexPath::Standard);
		};

		{
			SCOPED_TRACE("resolve: default");
			expectProbe(renderResolve(_materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve)), 255, 0.0f, 0.0f, 0.0f, 1.0f);
		}
		{
			SCOPED_TRACE("resolve: emissive + AO");
			expectProbe(renderResolve(resolvePso("CsVisBufferResolveEmissiveAoTest")), 255, 0.25f, 0.5f, 2.0f, 0.25f);
		}
		{
			SCOPED_TRACE("resolve: unlit");
			expectProbe(renderResolve(resolvePso("CsVisBufferResolveUnlitTest")), 224, 0.75f, 0.5f, 0.125f, 1.0f);
		}
		// ラスタの既定マテリアルはパラメータを読む(MeshFeature 単体ではマテリアルバッファが無い)ので、テスト材 2 種だけ。
		{
			SCOPED_TRACE("raster: emissive + AO");
			expectProbe(renderRaster(rasterPso("PsMeshGBufferEmissiveAoTest")), 255, 0.25f, 0.5f, 2.0f, 0.25f);
		}
		{
			SCOPED_TRACE("raster: unlit");
			expectProbe(renderRaster(rasterPso("PsMeshGBufferUnlitTest")), 224, 0.75f, 0.5f, 0.125f, 1.0f);
		}

		// 頂点カラー / UV1(VertexColorUv1.md): emissive = (color0.r, uv1.y, |uv1 の x 微分|)。
		// 持たないメッシュ(このクアッド)は既定値 = 白 / UV1 = UV0(= 0)/ 微分 0。
		{
			SCOPED_TRACE("vertex attributes: none = defaults");
			for (const Probe& probe : { renderResolve(resolvePso("CsVisBufferResolveVertexAttributesTest")),
				renderRaster(rasterPso("PsMeshGBufferVertexAttributesTest")) })
			{
				EXPECT_NEAR(probe.emissive[0], 1.0f, 1.0e-3f);
				EXPECT_NEAR(probe.emissive[1], 0.0f, 1.0e-3f);
				EXPECT_NEAR(probe.emissive[2], 0.0f, 1.0e-3f);
			}
		}
		{
			// 頂点ごとに違う値(位置の一次式)= 補間が 3 頂点を正しく引いているか(全頂点同じ値だと「頂点 0 だけ読む」を見逃す)。
			// 色 r = x + 0.5、uv1 = ((x + 0.5) * 4, y + 0.5)。画面中心(x, y ≈ 0)では r ≈ 0.5・uv1.y ≈ 0.5、uv1 の x 微分 > 0。
			RenderMeshData attributed{ MakeQuadMesh() };
			for (const StaticMeshVertex& vertex : attributed.vertices)
			{
				StaticMeshVertexAttributes attributes{};
				attributes.color0[0] = static_cast<uint8_t>((vertex.position[0] + 0.5f) * 255.0f + 0.5f);
				attributes.color0[1] = 0;
				attributes.color0[2] = 0;
				attributes.color0[3] = 255;
				attributes.uv1[0] = (vertex.position[0] + 0.5f) * 4.0f;
				attributes.uv1[1] = vertex.position[1] + 0.5f;
				attributed.vertexAttributes.push_back(attributes);
			}
			attributed.vertexAttributeFlags = kMeshVertexAttributeAll;
			BuildMeshlets(attributed);
			_resource.Destroy(*_device);
			_resource = StaticMeshRenderResource::Create(*_device, *_uploads, attributed, u8"VertexAttributesQuad");
			_uploads->Flush();
			SCOPED_TRACE("vertex attributes: color + uv1");
			const Probe resolved{ renderResolve(resolvePso("CsVisBufferResolveVertexAttributesTest")) };
			const Probe rasterized{ renderRaster(rasterPso("PsMeshGBufferVertexAttributesTest")) };
			for (const Probe* probe : { &resolved, &rasterized })
			{
				EXPECT_NEAR(probe->emissive[0], 0.5f, 0.05f) << "頂点カラーの補間(頂点の取り違えなら 0 か 1 に寄る)";
				EXPECT_NEAR(probe->emissive[1], 0.5f, 0.05f) << "UV1 の補間";
				EXPECT_GT(probe->emissive[2], 0.05f) << "UV1 の微分が 0(ミップ選択が壊れる)";
			}
			EXPECT_NEAR(resolved.emissive[0], rasterized.emissive[0], 2.0e-3f) << "リゾルブとラスタで頂点カラーが違う";
			EXPECT_NEAR(resolved.emissive[1], rasterized.emissive[1], 2.0e-3f) << "リゾルブとラスタで UV1 が違う";
			EXPECT_NEAR(resolved.emissive[2], rasterized.emissive[2], resolved.emissive[2] * 0.05f)
				<< "リゾルブ(解析的微分)とラスタ(ddx)で UV1 の微分が違う";
		}
		{
			// オブジェクトの行列(MaterialObjectContext.md O1): emissive = A⁻¹·(1,0,0) + 原点 + 4。A = Z 軸 30° の回転 × 非一様スケール
			// (2, 0.5, 1)。転置して渡すと (0.5cos, 0.5sin, 0) になり、正しい (cos/2, −2sin, 0) と区別できる。
			// クアッドは画面中心(ワールドの原点付近)を覆ったまま(原点に来る局所点 ≈ (−0.09, −0.25))。
			SCOPED_TRACE("object context: transform");
			const float angle{ Math::Pi / 6.0f };
			const Vector3f translation{ 0.1f, 0.2f, 0.3f };
			const Matrix44f model{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 2.0f, 0.5f, 1.0f }, Quaternion::FromRotationZ(angle), translation) };
			// 期待値は CPU の逆行列から(手の式 (cos/2, −2sin, 0) は回転の向きの規約に依るので使わない)。
			const Vector4f inverseX{ model.InverseFast() * Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f } };
			const Vector4f origin{ model.GetColumn(3) };
			const float expected[3]{
				inverseX.GetX() + origin.GetX() + 4.0f,
				inverseX.GetY() + origin.GetY() + 4.0f,
				inverseX.GetZ() + origin.GetZ() + 4.0f };
			const Probe resolved{ renderResolve(resolvePso("CsVisBufferResolveObjectContextTest"), model) };
			const Probe rasterized{ renderRaster(rasterPso("PsMeshGBufferObjectContextTest"), model) };
			for (const Probe* probe : { &resolved, &rasterized })
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					// G-Buffer3 は RGBA16F(4〜8 の刻み 2^-8)。
					EXPECT_NEAR(probe->emissive[i], expected[i], 8.0e-3f) << "成分 " << i << "(リゾルブ / ラスタの順)";
				}
			}
		}
		{
			// 範囲・乱数・露出(MaterialObjectContext.md O2〜O4): emissive = (Extent.x + Center.z, 乱数, 露出)。クアッドの AABB は
			// 中心 (0, 0, 0.5)・半分 (0.5, 0.5, 0) = 1.0。乱数は CPU で同じ式(PCG ハッシュの上位 24bit)から。露出はテストのビュー定数が
			// 未設定 = 1。種は列 0 の w(VisBuffer)と push 定数(ラスタ)で別々に運ぶので、両方が同じ値になることを見る。
			// 列 0 の w を種に使っても行列としては見えない(w を 0 に戻し忘れると変換が壊れて画面中心に何も描かれない)。
			SCOPED_TRACE("object context: bounds / random / exposure");
			const uint32_t seed{ 0x9E3779B9u };
			const auto pcgHash = [](const uint32_t v)
			{
				const uint32_t state{ v * 747796405u + 2891336453u };
				const uint32_t word{ ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u };
				return (word >> 22u) ^ word;
			};
			const float expectedRandom{ static_cast<float>(pcgHash(seed) >> 8) * (1.0f / 16777216.0f) };
			const Matrix44f model{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 2.0f, 0.5f, 1.0f }, Quaternion::FromRotationZ(Math::Pi / 6.0f), Vector3f{ 0.1f, 0.2f, 0.3f }) };
			const Probe resolved{ renderResolve(resolvePso("CsVisBufferResolveObjectBoundsRandomTest"), model, seed) };
			const Probe rasterized{ renderRaster(rasterPso("PsMeshGBufferObjectBoundsRandomTest"), model, nullptr, 0, seed) };
			for (const Probe* probe : { &resolved, &rasterized })
			{
				EXPECT_NEAR(probe->emissive[0], 1.0f, 1.0e-3f) << "Object Bounds(Extent.x + Center.z)(リゾルブ / ラスタの順)";
				EXPECT_NEAR(probe->emissive[1], expectedRandom, 1.0e-3f) << "Per-Instance Random";
				EXPECT_NEAR(probe->emissive[2], 1.0f, 1.0e-3f) << "Exposure(未設定 = 1)";
			}
			EXPECT_GT(expectedRandom, 0.0f);

			// 露出の受け渡し(ラスタ = ビュー定数 / VisBuffer = リゾルブの定数): Manual の値 → 初期化済みの自動露出の状態(状態が勝つ)。
			// 状態バッファは AutoExposure の 12B({exposure, ev100, magic})。
			struct ExposureStateBytes final
			{
				float exposure;
				float ev100;
				uint32_t magic;
			};
			const rhi::BufferHandle exposureState{ _device->CreateBuffer({ .sizeInBytes = sizeof(ExposureStateBytes),
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"MaterialExposureState" }) };
			const ExposureStateBytes stateBytes{ 0.25f, 10.0f, 0xA1B2C3D4u };
			std::memcpy(_device->GetMappedAddress(exposureState), &stateBytes, sizeof(stateBytes));
			const uint32_t statePlusOne{ _device->GetSrvIndex(exposureState) + 1u };
			struct ExposureCase final
			{
				const char* name;
				uint32_t stateSrvPlusOne;
				float manual;
				float expected;
			};
			for (const ExposureCase& c : { ExposureCase{ "manual 2", 0u, 2.0f, 2.0f }, ExposureCase{ "auto state 0.25", statePlusOne, 2.0f, 0.25f } })
			{
				SCOPED_TRACE(c.name);
				const Probe resolvedExposure{ renderResolve(resolvePso("CsVisBufferResolveObjectBoundsRandomTest"), model, seed,
					c.stateSrvPlusOne, c.manual) };
				const Probe rasterizedExposure{ renderRaster(rasterPso("PsMeshGBufferObjectBoundsRandomTest"), model, nullptr, 0, seed,
					c.stateSrvPlusOne, c.manual) };
				EXPECT_NEAR(resolvedExposure.emissive[2], c.expected, 1.0e-3f) << "VisBuffer リゾルブの露出";
				EXPECT_NEAR(rasterizedExposure.emissive[2], c.expected, 1.0e-3f) << "ラスタ(ビュー定数)の露出";
			}
			_device->DestroyBuffer(exposureState);
		}
		{
			// 頂点段(WPO)の行列: ワールド +Z 0.25 の変位をオブジェクト空間へ戻して足す → 画面中心の画素のワールド Z = 板の Z + 0.25。
			// 頂点段の行列が単位行列のままだと、Z のスケール 2 が掛かって +0.5 になる(WPO は ラスタ経路だけ = VisBuffer に入らない)。
			SCOPED_TRACE("object context: vertex stage");
			const Matrix44f model{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 2.0f, 0.5f, 2.0f }, Quaternion::FromRotationZ(Math::Pi / 6.0f), Vector3f{ 0.1f, 0.2f, 0.3f }) };
			const RenderMeshData quad{ MakeQuadMesh() };
			const Vector4f plane{ model * Vector4f{ quad.vertices[0].position[0], quad.vertices[0].position[1],
				quad.vertices[0].position[2], 1.0f } };
			MaterialSystem materials{ *_device };
			const uint32_t paramOffset{ materials.Register(GpuMaterial{}) };
			const rhi::PipelineHandle pipeline{ _materialShaders->GetOrCreate("gbuffer-object-offset-test",
				_shaders->GetBytecode("Passes.MeshGBuffer", "PsMeshGBufferObjectOffsetTest"), MaterialVertexPath::Standard,
				_shaders->GetBytecode("Passes.MeshGBuffer", "VsMeshGBufferObjectOffsetTest")) };
			const Probe rasterized{ renderRaster(pipeline, model, &materials, paramOffset) };
			// G-Buffer3 は RGBA16F(1〜2 の刻み 2^-10)。
			EXPECT_NEAR(rasterized.emissive[2], plane.GetZ() + 0.25f, 4.0e-3f) << "頂点段の行列(vctx.localToWorld)が届いていない";
		}
		_device->DestroyBuffer(materialParams);
	}

	/**
	* TwoSided(Foliage.md M1)の裏面: 裏から見た両面の板は、ラスタ経路(SV_IsFrontFace + gMaterialFlags)でも
	* VisBuffer リゾルブ(幾何法線と視線)でも、G-Buffer の法線がカメラ側を向く(= 反転される)。
	* クアッドは法線 -Z・z = 0.5。カメラは +Z 側(0,0,2)から -Z を向く = クアッドの裏を見る。
	*/
	TEST_F(MeshletVisBufferTest, TwoSidedBackFaceNormalFacesCameraInBothWriters)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"TwoSidedBackQuad");
		_uploads->Flush();

		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 2.0f }).InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		const Vector3f cameraPos{ 0.0f, 0.0f, 2.0f };

		MeshMaterialBinding binding{ MakeDefaultBinding() };
		binding.twoSided = true;
		const Span<const std::byte> ps{ _shaders->GetBytecode("Passes.MeshGBuffer", "PsMeshGBufferEmissiveAoTest") };
		binding.pipeline = _materialShaders->GetOrCreate("twosided-back-test-ps", ps, MaterialVertexPath::Standard,
			Span<const std::byte>{}, /*mirrored*/ false, /*twoSided*/ true);
		binding.mirroredPipeline = _materialShaders->GetOrCreate("twosided-back-test-ps", ps, MaterialVertexPath::Standard,
			Span<const std::byte>{}, /*mirrored*/ true, /*twoSided*/ true);
		binding.resolvePipeline = _materialShaders->GetOrCreate("twosided-back-test-cs",
			_shaders->GetBytecode("Passes.VisBufferResolve", "CsVisBufferResolveEmissiveAoTest"), MaterialVertexPath::VisBufferResolve);

		// 中心画素の G-Buffer1(R16G16F の oct 符号化 [0,1]。+Z = (0.5, 0.5) / -Z = 隅)を読む。
		const auto readNormal = [&](RenderGraph& graph, const GBufferOutput& gbuffer, uint16_t out[2])
		{
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"TwoSidedNormalReadback" }) };
			const RGBufferHandle handle{ graph.ImportBuffer(u8"TwoSidedNormalReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyPassData
			{
				RGTextureSRV normal{};
			};
			graph.AddComputePass<CopyPassData>(u8"TwoSidedNormalCopy",
				[&](ComputePassBuilder& builder, CopyPassData& data)
				{
					data.normal = builder.Read(graph.CreateSRV(gbuffer.normal), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(handle, rhi::PipelineAccess::CopyDst);
				},
				[readback, texture = gbuffer.normal](const RenderGraphRegistry& registry, const CopyPassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(texture), 0, 0);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			std::memcpy(out, static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) + 32 * 256 + 32 * 4, sizeof(uint16_t) * 2);
			_device->DestroyBuffer(readback);
		};
		constexpr uint16_t kHalfHalf{ 0x3800 }; // half の 0.5 = oct の +Z

		// 鏡映(det<0。X を -1)= mirroredPipeline(巻き順反転)でも同じ結果になること。クアッドは X 対称なので見た目は同じ位置。
		const Matrix44f mirror{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };
		for (const bool mirrored : { false, true })
		{
			SCOPED_TRACE(mirrored ? "raster mirrored" : "raster");
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, mirrored ? mirror : Matrix44f::Identity) };
			using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
			PerViewConstants perView{};
			perView.viewProj = viewProj;
			perView.invViewProj = viewProj.InverseFast();
			perView.cameraWorldPos = cameraPos;
			perView.prevViewProj = viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
			RenderView view{};
			view.SetDimensions(64, 64);
			view.SetViewTransforms(worldToView, viewToClip);
			view.SetViewConstants(viewConstants.gpuAddress);
			DrawListMask mask{};
			mask.Set(DrawListTags::GBuffer);
			view.SetDrawListMask(mask);
			meshes.CollectDrawPackets(view);
			ASSERT_EQ(view.GetDrawPacketCount(DrawListTags::GBuffer), 1u);
			RenderGraph graph{ *_device, *_pool };
			const GBufferOutput gbuffer{ AddGBufferPass(graph, 64, 64, view.GetDrawList(DrawListTags::GBuffer)) };
			uint16_t normal[2]{};
			readNormal(graph, gbuffer, normal);
			EXPECT_EQ(normal[0], kHalfHalf) << "裏面の法線は +Z(カメラ側)へ反転される";
			EXPECT_EQ(normal[1], kHalfHalf);
			meshes.ReleaseMesh(handle);
		}
		for (const bool mirrored : { false, true })
		{
			SCOPED_TRACE(mirrored ? "resolve mirrored" : "resolve");
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, mirrored ? mirror : Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanes(viewProj, cullView.frustumPlanes);
			cullView.cameraPos = cameraPos;
			cullView.viewForward = CameraForwardFromWorldToView(worldToView);
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, cullView) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };
			const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis, viewProj, cameraPos,
				MaterialBufferRef{ .srvIndex = 0xFFFFFFFFu }) };
			uint16_t normal[2]{};
			readNormal(graph, gbuffer, normal);
			EXPECT_EQ(normal[0], kHalfHalf) << "裏面の法線は +Z(カメラ側)へ反転される";
			EXPECT_EQ(normal[1], kHalfHalf);
			meshes.ReleaseMesh(handle);
		}
	}

	/**
	* 影の面の扱い(RenderPipeline.md §2-1-i): **片面は表面だけが影を落とす**・両面は裏表とも・鏡映インスタンスも同じ結果。
	* クアッド(法線 -Z・z = 0.5)を、表側(ライト (0,0,-5) から +Z を見る)と裏側((0,0,5) から -Z を見る)から
	* 正射影の影マップへ描き、書かれた画素数を数える。ライト基底はエンジンと同じ作り(right = cross(forward, seed)・
	* up = cross(right, forward) = right × up = back の右手系)。レガシー経路(MeshFeature の ShadowDepth packet + 共通 PSO 3 種)と
	* メッシュレット経路(MeshletShadowPass の片面/両面 2 dispatch)の両方で同じ結果になること。
	*/
	TEST_F(MeshletVisBufferTest, ShadowCastsFromFrontFacesOnlyForSingleSided)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowSidedQuad");
		_uploads->Flush();

		constexpr float kOrthoRadius{ 2.0f };
		constexpr float kFarZ{ 10.0f };
		constexpr uint32_t kResolution{ 64 };
		// エンジンのライト基底(CSM/スポットと同じ式)。
		const auto lightViewProj = [&](const Vector3f& eye, const Vector3f& forward)
		{
			const Vector3f seed{ 0.0f, 1.0f, 0.0f };
			const Vector3f right{ Vector3f::Cross(forward, seed).NormalizedUnsafe() }; // エンジンと同じ右手系の基底
			const Vector3f up{ Vector3f::Cross(right, forward) };
			const Vector3f back{ -forward.GetX(), -forward.GetY(), -forward.GetZ() };
			return MakeOrthoStandardZ(kOrthoRadius, kFarZ) * MakeLightView(right, up, back, eye);
		};

		// 共通 PSO(CascadedShadowRenderer と同じ記述)。
		rhi::GraphicsPipelineDesc depthDesc{};
		depthDesc.vertexShader = _shaders->GetBytecode("Passes.ShadowDepth", "VsShadowDepth");
		depthDesc.pixelShader = _shaders->GetBytecode("Passes.ShadowDepth", "PsShadowDepth");
		depthDesc.topology = rhi::PrimitiveTopology::TriangleList;
		depthDesc.raster.depthClipEnable = false;
		depthDesc.depthStencil.depthTestEnable = true;
		depthDesc.depthStencil.depthWriteEnable = true;
		depthDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		depthDesc.numColorTargets = 0;
		depthDesc.depthFormat = rhi::TextureFormat::D32_Float;
		depthDesc.debugName = u8"ShadowSidedTestPipeline";
		const ShadowPipelineSet legacyPipelines{ CreateShadowPipelineSet(*_psoCache, depthDesc) };

		const auto countWritten = [&](const bool lightBehind, const bool twoSided, const bool mirrored, const bool meshletPath)
		{
			const Matrix44f viewProj{ lightBehind
				? lightViewProj(Vector3f{ 0.0f, 0.0f, 5.0f }, Vector3f{ 0.0f, 0.0f, -1.0f })
				: lightViewProj(Vector3f{ 0.0f, 0.0f, -5.0f }, Vector3f{ 0.0f, 0.0f, 1.0f }) };
			MeshMaterialBinding binding{ MakeDefaultBinding() };
			binding.twoSided = twoSided;
			const Matrix44f transform{ mirrored
				? Matrix44f::FromScaleRotationTranslation(Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)
				: Matrix44f::Identity };
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, transform) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);

			RenderView view{};
			view.SetDimensions(kResolution, kResolution);
			DrawListMask mask{};
			mask.Set(DrawListTags::ShadowDepth);
			view.SetDrawListMask(mask);
			if (!meshletPath)
			{
				meshes.CollectDrawPackets(view);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::ShadowDepth), 1u);
			}
			const Span<const DrawPacket> packets{ view.GetDrawList(DrawListTags::ShadowDepth) };
			const rhi::GpuVirtualAddress viewConstants{ AllocateShadowViewConstants(*_device, viewProj) };

			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanesStandardZ(viewProj, cullView.frustumPlanes);
			cullView.orthoLod = true;
			cullView.coneCullEnabled = false;
			cullView.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
			cullView.lodPixelThreshold = 0.0f;
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullOutputs cullOutputs{};
			if (meshletPath)
			{
				cullOutputs = cull.AddPasses(graph, scene, cullView);
			}

			rhi::TextureDesc mapDesc{};
			mapDesc.width = kResolution;
			mapDesc.height = kResolution;
			mapDesc.format = rhi::TextureFormat::D32_Float;
			mapDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			mapDesc.clearDepth = 1.0f;
			const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowSidedMap", mapDesc) };
			struct ShadowPassData
			{
				RGTextureHandle depth{};
				MeshletShadowDraw draw{};
			};
			graph.AddRasterPass<ShadowPassData>(u8"ShadowSidedPass",
				[&](RasterPassBuilder& builder, ShadowPassData& data)
				{
					data.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					if (meshletPath)
					{
						data.draw = shadowPass.Declare(builder, scene, cullOutputs);
					}
				},
				[&](const RenderGraphRegistry& registry, const ShadowPassData& data, rhi::CommandContext& ctx)
				{
					if (meshletPath)
					{
						shadowPass.ExecuteDepth(registry, data.draw, ctx, viewProj);
						return;
					}
					ctx.SetPipeline(legacyPipelines.Get(ShadowCullVariant::SingleSided));
					SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants);
					ExecuteShadowPackets(ctx, legacyPipelines, packets, ShadowPacketMode::HonorMasked);
				});
			constexpr uint64_t kBytes{ kResolution * kResolution * 4ull };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowSidedReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowSidedReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGTextureSRV depth{};
			};
			graph.AddComputePass<CopyData>(u8"ShadowSidedCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.depth = builder.Read(graph.CreateSRV(shadowMap), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, shadowMap](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(shadowMap), 0, 0);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const auto* depth{ static_cast<const float*>(_device->GetMappedAddress(readback)) };
			uint32_t written{ 0 };
			for (uint32_t i = 0; i < kResolution * kResolution; ++i)
			{
				if (depth[i] < 1.0f) { ++written; }
			}
			_device->DestroyBuffer(readback);
			meshes.ReleaseMesh(handle);
			return written;
		};

		for (const bool meshletPath : { false, true })
		{
			for (const bool mirrored : { false, true })
			{
				SCOPED_TRACE(std::string{ meshletPath ? "meshlet" : "legacy" } + (mirrored ? " mirrored" : ""));
				EXPECT_GT(countWritten(/*lightBehind*/ false, /*twoSided*/ false, mirrored, meshletPath), 16u) << "片面の表はライトに向けば影を落とす";
				EXPECT_EQ(countWritten(/*lightBehind*/ true, /*twoSided*/ false, mirrored, meshletPath), 0u) << "片面の裏は影を落とさない";
				EXPECT_GT(countWritten(/*lightBehind*/ true, /*twoSided*/ true, mirrored, meshletPath), 16u) << "両面は裏からも影を落とす";
			}
		}
	}

	/**
	* メッシュレット影の Masked(Docs/Design/MeshletShadowMasked.md)の共通部品: クアッド(法線 -Z・z = 0.5)を
	* 正面のライト((0,0,-5) から +Z)の正射影で、メッシュレット影の深度の経路(MeshletShadowPass::ExecuteDepth)だけで描き、
	* 影マップに書かれた画素数を返す。Masked のバケットは material(マスクのパラメータの引き先と時刻)が有効なときだけ描かれる。
	*/
	class MeshletShadowMaskedHarness final
	{
	public:
		static constexpr float kOrthoRadius{ 2.0f };
		static constexpr float kFarZ{ 10.0f };
		static constexpr uint32_t kResolution{ 64 };

		MeshletShadowMaskedHarness(rhi::Device& device, RenderGraphResourcePool& pool, ShaderLibrary& shaders, PsoCache& psoCache)
			: _device{ device }, _pool{ pool }, _shaders{ shaders }, _psoCache{ psoCache }
		{
			const Vector3f forward{ 0.0f, 0.0f, 1.0f };
			const Vector3f seed{ 0.0f, 1.0f, 0.0f };
			const Vector3f right{ Vector3f::Cross(forward, seed).NormalizedUnsafe() }; // エンジンと同じ右手系の基底
			const Vector3f up{ Vector3f::Cross(right, forward) };
			const Vector3f back{ 0.0f, 0.0f, -1.0f };
			_viewProj = MakeOrthoStandardZ(kOrthoRadius, kFarZ) * MakeLightView(right, up, back, Vector3f{ 0.0f, 0.0f, -5.0f });
		}

		/**
		* binCounts(任意)= Masked のビンの要素数(ビン = バケット × 2 + ラスタの種類)の読み戻し。ビン分けを積まなかったら空。
		*/
		[[nodiscard]] uint32_t CountWritten(const MeshletScene& scene, const MeshletShadowMaterialInputs& material,
			std::vector<uint32_t>* binCounts = nullptr) const
		{
			const std::vector<float> depth{ RenderDepth(scene, material, /*swRaster*/ false, binCounts) };
			uint32_t written{ 0 };
			for (const float d : depth)
			{
				if (d < 1.0f)
				{
					++written;
				}
			}
			return written;
		}

		/** ビン分けの読み戻し(不透明のビンのテスト用)。 */
		struct BinReadback final
		{
			uint32_t live{ 0 };            // 詰め後の生存クラスタ数(counters[byte8])
			uint32_t hwCount{ 0 };         // HW 担当の数(counters[byte16]。[HW][SW] に詰めていなければ live と同じ)
			uint32_t opaqueBinBase{ 0xFFFFFFFFu };
			std::vector<uint32_t> visibleInstance{}; // 可視リストの slot → インスタンス番号
			std::vector<uint32_t> ranges{};          // {offset, count} × ビン数
			std::vector<uint32_t> binned{};          // 並べたリスト(slot)
		};

		/**
		* 影マップの深度(kResolution²)。swRaster = 不透明を SW ラスタで描く(r.Shadow.Meshlet.SwRaster 1 と同じ経路。swThreshold = 振り分けの
		* 投影半径の上限 = 既定は全部 SW)。opaqueBins = false は比較用(不透明は従来の全体 2 回の起動)。readback = ビン分けの読み戻し。
		*/
		[[nodiscard]] std::vector<float> RenderDepth(const MeshletScene& scene, const MeshletShadowMaterialInputs& material,
			const bool swRaster, std::vector<uint32_t>* binCounts = nullptr, const bool opaqueBins = true,
			BinReadback* readbackOut = nullptr, const float swThreshold = 1.0e9f,
			const uint32_t swClustersPerGroup = kShadowSwClustersPerGroup, void (*editCullView)(MeshletCullViewParams&) = nullptr,
			const bool swWavePack = false, const bool swScanline = false, std::array<uint32_t, 2>* swLoops = nullptr) const
		{
			MeshletCullViewParams cullView{};
			BuildMeshletFrustumPlanesStandardZ(_viewProj, cullView.frustumPlanes);
			cullView.orthoLod = true;
			cullView.coneCullEnabled = false;
			cullView.lodScale = static_cast<float>(kResolution) / (2.0f * kOrthoRadius);
			cullView.lodPixelThreshold = 0.0f;
			// SW: しきい値を十分大きくして全クラスタを SW 担当へ振り分ける(カリングが [HW][SW] の 2 区画に詰める)。
			cullView.swPixelThreshold = swRaster ? swThreshold : 0.0f;
			cullView.swClustersPerGroup = swClustersPerGroup; // 本番の影のカリング(BuildCascadeCullView)と同じ
			if (editCullView != nullptr)
			{
				editCullView(cullView);
			}
			MeshletCullPass cull{ _device, _shaders, _psoCache };
			MeshletShadowPass shadowPass{ _device, _shaders, _psoCache };
			shadowPass.SetSwWavePack(swWavePack); // r.Shadow.Meshlet.SwRaster.WavePack
			shadowPass.SetSwScanline(swScanline); // r.Shadow.Meshlet.SwRaster.Scanline
			RenderGraph graph{ _device, _pool };
			// 検証用カウンタ(描いたループ {スキャンライン版, 矩形版})。
			SwRasterTestCounters loopCounters{};
			if (swLoops != nullptr)
			{
				shadowPass.SetSwTestCountersForTests(loopCounters.Begin(_device, graph, u8"ShadowSwLoops"));
			}
			const MeshletCullOutputs cullOutputs{ cull.AddPasses(graph, scene, cullView) };
			const MeshletShadowBins bins{ shadowPass.AddBinPasses(graph, scene, cullOutputs, cullOutputs.meshDispatchArgs,
				/*appendRange*/ false, opaqueBins) };
			const MeshletShadowSw sw{ swRaster
				? shadowPass.AddSwRasterPasses(graph, scene, cullOutputs, _viewProj, kResolution, kResolution) : MeshletShadowSw{} };
			EXPECT_EQ(sw.IsValid(), swRaster) << "SW ラスタが積まれていない(カリングが SW 担当の区画を作っていない)";
			if (swLoops != nullptr)
			{
				loopCounters.AddReadback(graph);
			}

			rhi::TextureDesc mapDesc{};
			mapDesc.width = kResolution;
			mapDesc.height = kResolution;
			mapDesc.format = rhi::TextureFormat::D32_Float;
			mapDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			mapDesc.clearDepth = 1.0f;
			const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowMaskedMap", mapDesc) };
			struct ShadowPassData
			{
				RGTextureHandle depth{};
				MeshletShadowDraw draw{};
			};
			const Matrix44f viewProj{ _viewProj };
			graph.AddRasterPass<ShadowPassData>(u8"ShadowMaskedPass",
				[&](RasterPassBuilder& builder, ShadowPassData& data)
				{
					data.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					data.draw = shadowPass.Declare(builder, scene, cullOutputs, RGBufferHandle{}, 0u, material, bins, sw);
				},
				[&shadowPass, viewProj](const RenderGraphRegistry& registry, const ShadowPassData& data, rhi::CommandContext& ctx)
				{
					shadowPass.ExecuteDepth(registry, data.draw, ctx, viewProj);
				});
			constexpr uint64_t kBytes{ kResolution * kResolution * 4ull };
			const rhi::BufferHandle readback{ _device.CreateBuffer({ .sizeInBytes = kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowMaskedReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowMaskedReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGTextureSRV depth{};
			};
			graph.AddComputePass<CopyData>(u8"ShadowMaskedCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.depth = builder.Read(graph.CreateSRV(shadowMap), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, shadowMap](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(shadowMap), 0, 0);
				});
			// ビンの区画(uint2 {offset, count} × binCount)の読み戻し。
			const uint64_t rangeBytes{ static_cast<uint64_t>(bins.binCount) * 8 };
			rhi::BufferHandle rangeReadback{};
			if (binCounts != nullptr && bins.IsValid())
			{
				rangeReadback = _device.CreateBuffer({ .sizeInBytes = rangeBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowMaskedBinRanges" });
				const RGBufferHandle rangeReadbackHandle{ graph.ImportBuffer(u8"ShadowMaskedBinRanges", rangeReadback,
					rhi::BufferDesc{ .sizeInBytes = rangeBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct RangeCopyData
				{
					RGBufferReadAccess ranges{};
					RGBufferWriteAccess dst{};
				};
				graph.AddComputePass<RangeCopyData>(u8"ShadowMaskedBinRangesCopy",
					[&](ComputePassBuilder& builder, RangeCopyData& data)
					{
						data.ranges = builder.Read(bins.binRanges, rhi::PipelineAccess::CopySrc);
						data.dst = builder.Write(rangeReadbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[rangeReadback, rangeBytes](const RenderGraphRegistry& registry, const RangeCopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(rangeReadback, 0, registry.GetBuffer(data.ranges), 0, rangeBytes);
					});
			}
			// ビン分けの読み戻し: [counters 32B | 可視リスト capacity × 8 | ビンの区画 binCount × 8 | 並べたリスト capacity × 4]。
			const uint64_t listBytes{ static_cast<uint64_t>(cullOutputs.capacity) * 8 };
			const uint64_t rangesBytes{ static_cast<uint64_t>(bins.binCount) * 8 };
			const uint64_t binnedBytes{ static_cast<uint64_t>(cullOutputs.capacity) * 4 };
			rhi::BufferHandle binReadback{};
			// ビン分けが無い(SW だけ等)ときも counters と可視リストは読む(区画の数を前提の確認に使う)。
			const bool readBins{ bins.IsValid() };
			if (readbackOut != nullptr)
			{
				const uint64_t totalBytes{ 32 + listBytes + rangesBytes + binnedBytes };
				binReadback = _device.CreateBuffer({ .sizeInBytes = totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowBinReadback" });
				const RGBufferHandle binReadbackHandle{ graph.ImportBuffer(u8"ShadowBinReadback", binReadback,
					rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct BinCopyData
				{
					RGBufferReadAccess counters{};
					RGBufferReadAccess visibleList{};
					RGBufferReadAccess ranges{};
					RGBufferReadAccess binned{};
					RGBufferWriteAccess dst{};
				};
				graph.AddComputePass<BinCopyData>(u8"ShadowBinReadbackCopy",
					[&](ComputePassBuilder& builder, BinCopyData& data)
					{
						data.counters = builder.Read(cullOutputs.counters, rhi::PipelineAccess::CopySrc);
						data.visibleList = builder.Read(cullOutputs.visibleList, rhi::PipelineAccess::CopySrc);
						if (readBins)
						{
							data.ranges = builder.Read(bins.binRanges, rhi::PipelineAccess::CopySrc);
							data.binned = builder.Read(bins.binnedList, rhi::PipelineAccess::CopySrc);
						}
						data.dst = builder.Write(binReadbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[binReadback, listBytes, rangesBytes, binnedBytes, readBins](const RenderGraphRegistry& registry, const BinCopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(binReadback, 0, registry.GetBuffer(data.counters), 0, 32);
						ctx.CopyBuffer(binReadback, 32, registry.GetBuffer(data.visibleList), 0, listBytes);
						if (readBins)
						{
							ctx.CopyBuffer(binReadback, 32 + listBytes, registry.GetBuffer(data.ranges), 0, rangesBytes);
							ctx.CopyBuffer(binReadback, 32 + listBytes + rangesBytes, registry.GetBuffer(data.binned), 0, binnedBytes);
						}
					});
			}
			graph.Compile();
			_device.WaitCpu(graph.Execute());
			if (swLoops != nullptr)
			{
				*swLoops = loopCounters.ReadAndDestroy();
			}
			if (readbackOut != nullptr)
			{
				*readbackOut = BinReadback{};
				readbackOut->opaqueBinBase = bins.opaqueBinBase;
				if (binReadback.IsValid())
				{
					const auto* bytes{ static_cast<const uint8_t*>(_device.GetMappedAddress(binReadback)) };
					const auto* counters{ reinterpret_cast<const uint32_t*>(bytes) };
					readbackOut->live = (std::min)(counters[2], cullOutputs.capacity);
					readbackOut->hwCount = cullOutputs.swDispatchArgs.IsValid() ? (std::min)(counters[4], readbackOut->live) : readbackOut->live;
					const auto* list{ reinterpret_cast<const uint32_t*>(bytes + 32) };
					for (uint32_t i = 0; i < cullOutputs.capacity; ++i)
					{
						readbackOut->visibleInstance.push_back(list[i * 2]);
					}
					if (readBins)
					{
						const auto* ranges{ reinterpret_cast<const uint32_t*>(bytes + 32 + listBytes) };
						readbackOut->ranges.assign(ranges, ranges + bins.binCount * 2);
						const auto* binned{ reinterpret_cast<const uint32_t*>(bytes + 32 + listBytes + rangesBytes) };
						readbackOut->binned.assign(binned, binned + cullOutputs.capacity);
					}
					_device.DestroyBuffer(binReadback);
				}
			}
			if (binCounts != nullptr)
			{
				binCounts->clear();
				if (rangeReadback.IsValid())
				{
					const auto* ranges{ static_cast<const uint32_t*>(_device.GetMappedAddress(rangeReadback)) };
					for (uint32_t bin = 0; bin < bins.binCount; ++bin)
					{
						binCounts->push_back(ranges[bin * 2 + 1]);
					}
					_device.DestroyBuffer(rangeReadback);
				}
			}
			const auto* depth{ static_cast<const float*>(_device.GetMappedAddress(readback)) };
			std::vector<float> result(depth, depth + kResolution * kResolution);
			_device.DestroyBuffer(readback);
			return result;
		}

		/** RenderSharedSw の 1 ビュー(カリングのビューの書き換えと SW の振り分けのしきい値)。 */
		struct SharedSwView
		{
			void (*editCullView)(MeshletCullViewParams&){ nullptr };
			float swThreshold{ 1.0e9f };
			float clearDepth{ 1.0f }; // 影マップのクリア値(0 = 合成の画素が全部深度テストに落ちる)
		};
		/** RenderSharedSw の結果。maps = ビューごとの影マップ(width × height)。swDepth / tileMarks = 全ビューの後の共有の SW 深度と印。 */
		struct SharedSwResult
		{
			std::vector<std::vector<float>> maps{};
			std::vector<uint32_t> mergeInstances{}; // ビューごとの合成の DrawIndirect のインスタンス数(= 合成したタイル数)
			std::vector<uint32_t> swDepth{};
			std::vector<uint32_t> tileMarks{};
			uint32_t tilesX{ 0 };
			uint32_t tilesY{ 0 };
		};

		/**
		* 1 つのグラフで、1 枚の SW 深度(MeshletShadowPass::CreateSwTarget)を共有して views を順に描く(CSM のカスケードと同じ形。
		* Docs/Design/ShadowSwRasterSpeedup.md §5)。全ビューが SW の区画を作る(swThreshold > 0)こと。
		*/
		[[nodiscard]] SharedSwResult RenderSharedSw(const MeshletScene& scene, const Span<const SharedSwView> views,
			const uint32_t width, const uint32_t height, const bool asyncCompute = false) const
		{
			MeshletCullPass cull{ _device, _shaders, _psoCache };
			MeshletShadowPass shadowPass{ _device, _shaders, _psoCache };
			RenderGraph graph{ _device, _pool };
			// asyncCompute: 本番の CPU フィットの経路と同じく、カリング・SW のラスタ・一覧を compute キューへ
			// (共有の SW 深度が「合成(graphics)→ 次のビューの SW ラスタ(compute)」でキューを往復する)。
			// SW 深度の作成(クリア)は graphics に置く: グラフが compute から始まると、プールから借りたバッファの前回の状態が
			// graphics 専用のとき受け渡し先の graphics のバッチが無く RenderGraph が assert する(本番は影の前に graphics のパスがある)。
			const MeshletShadowSw target{ shadowPass.CreateSwTarget(graph, width, height) };
			const uint64_t mapBytes{ uint64_t{ width } * height * 4 };
			const uint64_t markBytes{ uint64_t{ (target.tilesX * target.tilesY + 31) / 32 } * 4 };
			const uint64_t viewCount{ views.size() };
			const uint64_t totalBytes{ viewCount * (mapBytes + 16) + mapBytes + markBytes };
			const rhi::BufferHandle readback{ _device.CreateBuffer({ .sizeInBytes = totalBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowSharedSwReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowSharedSwReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			const Matrix44f viewProj{ _viewProj };
			for (uint64_t v = 0; v < viewCount; ++v)
			{
				MeshletCullViewParams cullView{};
				BuildMeshletFrustumPlanesStandardZ(_viewProj, cullView.frustumPlanes);
				cullView.orthoLod = true;
				cullView.coneCullEnabled = false;
				cullView.lodScale = static_cast<float>(width) / (2.0f * kOrthoRadius);
				cullView.lodPixelThreshold = 0.0f;
				cullView.swPixelThreshold = views[v].swThreshold;
				cullView.swClustersPerGroup = kShadowSwClustersPerGroup;
				if (views[v].editCullView != nullptr)
				{
					views[v].editCullView(cullView);
				}
				MeshletCullOutputs cullOutputs{};
				MeshletShadowSw sw{};
				{
					const RenderGraph::AsyncComputeScope asyncScope{ graph, asyncCompute };
					cullOutputs = cull.AddPasses(graph, scene, cullView);
					sw = shadowPass.AddSwRasterPasses(graph, scene, cullOutputs, _viewProj, target);
				}
				const MeshletShadowBins bins{ shadowPass.AddBinPasses(graph, scene, cullOutputs, cullOutputs.meshDispatchArgs) };
				EXPECT_TRUE(sw.IsValid()) << "ビュー " << v << " が SW の区画を作っていない";
				rhi::TextureDesc mapDesc{};
				mapDesc.width = width;
				mapDesc.height = height;
				mapDesc.format = rhi::TextureFormat::D32_Float;
				mapDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				mapDesc.clearDepth = views[v].clearDepth;
				const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowSharedSwMap", mapDesc) };
				struct ShadowPassData
				{
					MeshletShadowDraw draw{};
				};
				graph.AddRasterPass<ShadowPassData>(u8"ShadowSharedSwPass",
					[&](RasterPassBuilder& builder, ShadowPassData& data)
					{
						(void)builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, views[v].clearDepth);
						data.draw = shadowPass.Declare(builder, scene, cullOutputs, RGBufferHandle{}, 0u, MeshletShadowMaterialInputs{}, bins, sw);
					},
					[&shadowPass, viewProj](const RenderGraphRegistry& registry, const ShadowPassData& data, rhi::CommandContext& ctx)
					{
						shadowPass.ExecuteDepth(registry, data.draw, ctx, viewProj);
					});
				struct CopyData
				{
					RGTextureSRV map{};
					RGBufferReadAccess args{};
				};
				graph.AddComputePass<CopyData>(u8"ShadowSharedSwCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.map = builder.Read(graph.CreateSRV(shadowMap), rhi::PipelineAccess::CopySrc);
						if (sw.IsValid())
						{
							data.args = builder.Read(sw.mergeArgs, rhi::PipelineAccess::CopySrc);
						}
						(void)builder.ReadWrite(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, shadowMap, mapBytes, v, viewCount](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, v * mapBytes, registry.GetTexture(shadowMap), 0, 0);
						if (data.args.IsValid())
						{
							ctx.CopyBuffer(readback, viewCount * mapBytes + v * 16, registry.GetBuffer(data.args), 0, 16);
						}
					});
			}
			struct TargetCopyData
			{
				RGBufferReadAccess depth{};
				RGBufferReadAccess marks{};
			};
			graph.AddComputePass<TargetCopyData>(u8"ShadowSharedSwTargetCopy",
				[&](ComputePassBuilder& builder, TargetCopyData& data)
				{
					data.depth = builder.Read(target.depth, rhi::PipelineAccess::CopySrc);
					data.marks = builder.Read(target.tileMarks, rhi::PipelineAccess::CopySrc);
					(void)builder.ReadWrite(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, mapBytes, markBytes, viewCount](const RenderGraphRegistry& registry, const TargetCopyData& data, rhi::CommandContext& ctx)
				{
					const uint64_t base{ viewCount * (mapBytes + 16) };
					ctx.CopyBuffer(readback, base, registry.GetBuffer(data.depth), 0, mapBytes);
					ctx.CopyBuffer(readback, base + mapBytes, registry.GetBuffer(data.marks), 0, markBytes);
				});
			graph.Compile();
			_device.WaitCpu(graph.Execute());

			SharedSwResult result{};
			result.tilesX = target.tilesX;
			result.tilesY = target.tilesY;
			const auto* bytes{ static_cast<const uint8_t*>(_device.GetMappedAddress(readback)) };
			for (uint64_t v = 0; v < viewCount; ++v)
			{
				const auto* map{ reinterpret_cast<const float*>(bytes + v * mapBytes) };
				result.maps.emplace_back(map, map + uint64_t{ width } * height);
				const auto* args{ reinterpret_cast<const uint32_t*>(bytes + viewCount * mapBytes + v * 16) };
				result.mergeInstances.push_back(args[1]);
			}
			const uint64_t base{ viewCount * (mapBytes + 16) };
			const auto* swDepth{ reinterpret_cast<const uint32_t*>(bytes + base) };
			result.swDepth.assign(swDepth, swDepth + uint64_t{ width } * height);
			const auto* marks{ reinterpret_cast<const uint32_t*>(bytes + base + mapBytes) };
			result.tileMarks.assign(marks, marks + markBytes / 4);
			_device.DestroyBuffer(readback);
			return result;
		}

	private:
		rhi::Device& _device;
		RenderGraphResourcePool& _pool;
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
		Matrix44f _viewProj{ Matrix44f::Identity };
	};

	/** マスクのパラメータの引き先(テスト材が読む 16B)を作る。 */
	[[nodiscard]] rhi::BufferHandle CreateShadowMaskParams(rhi::Device& device, const float split, const float timeScale)
	{
		const rhi::BufferHandle buffer{ device.CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ShadowMaskParams" }) };
		const float values[4]{ split, timeScale, 0.0f, 0.0f };
		std::memcpy(device.GetMappedAddress(buffer), values, sizeof(values));
		return buffer;
	}

	/**
	* メッシュレット影の Masked: (a) 影 PSO のある Masked のスロットはバケット毎の Masked 影 MS がマスクを評価して描く(半分)、
	* (b) 共有 MS は Masked のスロットを描かない(マテリアルの入力が無い = バケットを描かないと 0)、
	* (c) 影 PSO が無い Masked のスロットは GPU では描かれない(従来経路の担当)。
	* GBV 付き: 色ターゲット無しの PSO に主ビューのマスク PS(payload を SV_Target0 に返す)を付けても警告が出ないことも見る。
	*/
	TEST_F(MeshletVisBufferGbvTest, MeshletShadowMaskedDrawsByBucketOnly)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : meshData.vertices)
		{
			v.uv[0] = v.position[0] + 0.5f;
			v.uv[1] = v.position[1] + 0.5f;
		}
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowMaskedQuad");
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		const rhi::BufferHandle params{ CreateShadowMaskParams(*_device, 0.0f, 0.0f) };
		const MeshletShadowMaterialInputs material{ .materialBufferSrv = _device->GetSrvIndex(params), .timeSeconds = 0.0f };

		const auto countFor = [&](const MeshMaterialBinding& binding, const MeshletShadowMaterialInputs& inputs)
		{
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			const uint32_t written{ harness.CountWritten(scene, inputs) };
			meshes.ReleaseMesh(handle);
			return written;
		};

		const uint32_t full{ countFor(MakeDefaultBinding(), material) };
		ASSERT_GT(full, 64u) << "不透明のクアッドが影を落としていない(前提が壊れている)";

		const Span<const std::byte> maskPs{ _shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest") };
		MeshMaterialBinding masked{ MakeDefaultBinding() };
		masked.masked = true;
		masked.visBufferMaskPipeline = _materialShaders->GetOrCreate("shadow-masked-test", maskPs, MaterialVertexPath::VisBufferMask);
		masked.meshletShadowMaskPipeline = _materialShaders->GetOrCreate("shadow-masked-test", maskPs, MaterialVertexPath::MeshletShadowMask);
		ASSERT_TRUE(masked.visBufferMaskPipeline.IsValid());
		ASSERT_TRUE(masked.meshletShadowMaskPipeline.IsValid()) << "色ターゲット無しの影の PSO にマスク PS を付けられない";

		const uint32_t half{ countFor(masked, material) };
		EXPECT_NEAR(static_cast<double>(half), full / 2.0, 16.0) << "Masked の影が uv.x >= 0.5 を落としていない(" << half << " / " << full << ")";
		EXPECT_EQ(countFor(masked, MeshletShadowMaterialInputs{}), 0u)
			<< "共有 MS が Masked のスロットをマスク無しで描いている(マテリアルの入力が無い = Masked のバケットは描かない)";

		MeshMaterialBinding noShadowPso{ masked };
		noShadowPso.meshletShadowMaskPipeline = rhi::PipelineHandle{};
		EXPECT_EQ(countFor(noShadowPso, material), 0u) << "影 PSO の無い Masked のスロットを GPU が描いた(従来経路と二重になる)";
		_device->DestroyBuffer(params);
	}

	/**
	* Masked の影のマスクへ、パラメータの引き先(paramOffset / materialBufferSrv)・時刻・ワールド位置・頂点カラー・UV1 が届く。
	* 検証材 1: positionWS.x < split + time × timeScale(split 0・timeScale 1・time 0.25 = x < 0.25 = 3/4 が残る)。
	* 検証材 2: 頂点 α > 0.5 かつ uv1.y > 0.5(α = x < 0 側 1 / 反対側 0、uv1.y = 1 = 半分が残る)。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowMaskedReadsParamsTimeAndAttributes)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		for (const StaticMeshVertex& vertex : meshData.vertices)
		{
			StaticMeshVertexAttributes attributes{};
			attributes.color0[3] = vertex.position[0] < 0.0f ? 255 : 0;
			attributes.uv1[0] = 0.0f;
			attributes.uv1[1] = 1.0f;
			meshData.vertexAttributes.push_back(attributes);
		}
		meshData.vertexAttributeFlags = kMeshVertexAttributeAll;
		BuildMeshlets(meshData);
		ASSERT_EQ(meshData.meshlets.size(), 1u);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowMaskedAttributeQuad");
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };

		const auto countFor = [&](const char* entry, const MeshletShadowMaterialInputs& inputs)
		{
			MeshMaterialBinding binding{ MakeDefaultBinding() };
			const Span<const std::byte> ps{ _shaders->GetBytecode("Passes.VisBufferRaster", entry) };
			binding.masked = true;
			binding.visBufferMaskPipeline = _materialShaders->GetOrCreate(entry, ps, MaterialVertexPath::VisBufferMask);
			binding.meshletShadowMaskPipeline = _materialShaders->GetOrCreate(entry, ps, MaterialVertexPath::MeshletShadowMask);
			EXPECT_TRUE(binding.meshletShadowMaskPipeline.IsValid());
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, Matrix44f::Identity) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			const uint32_t written{ harness.CountWritten(scene, inputs) };
			meshes.ReleaseMesh(handle);
			return written;
		};

		const rhi::BufferHandle params{ CreateShadowMaskParams(*_device, 0.0f, 1.0f) };
		const MeshletShadowMaterialInputs material{ .materialBufferSrv = _device->GetSrvIndex(params), .timeSeconds = 0.25f };
		MeshFeature opaqueMeshes{ *_device };
		const MeshHandle opaqueHandle{ opaqueMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene opaqueScene{ *_device };
		opaqueScene.Update(opaqueMeshes);
		const uint32_t full{ harness.CountWritten(opaqueScene, material) };
		opaqueMeshes.ReleaseMesh(opaqueHandle);
		ASSERT_GT(full, 64u);

		const uint32_t paramTime{ countFor("PsVisBufferRasterParamTimeMaskTest", material) };
		EXPECT_NEAR(static_cast<double>(paramTime), full * 0.75, 16.0)
			<< "パラメータ・時刻・ワールド位置のどれかがマスクへ届いていない(" << paramTime << " / " << full << ")";
		const uint32_t attributes{ countFor("PsVisBufferRasterVertexAttributeMaskTest", material) };
		EXPECT_NEAR(static_cast<double>(attributes), full * 0.5, 16.0)
			<< "頂点カラー / UV1 がマスクへ届いていない(" << attributes << " / " << full << ")";
		_device->DestroyBuffer(params);
	}

	/**
	* 影の担当の一致(Docs/Design/MeshletShadowMasked.md §3.1・§3.3):
	* - CPU: メッシュレット影の対象で Masked・影 PSO あり = 深度の packet 0 / 影 PSO なし = そのサブメッシュの packet 1。
	*   距離マップの packet は Masked なら影 PSO の有無に依らず出る(距離マップの共有 MS は Masked を飛ばす)。
	* - GPU: 同じソース(同じリゾルブ PSO・同じマスク PS)で影 PSO の有無だけ違う binding を 2 つ置いても、バケットが分かれ、
	*   影 PSO のある方だけが GPU で描かれる(登録順を入れ替えても同じ)。分かれないと後から来た方で担当が変わり、欠落か二重になる。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowMaskedSplitsLegacyBySubMesh)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : meshData.vertices)
		{
			v.uv[0] = v.position[0] + 0.5f;
			v.uv[1] = v.position[1] + 0.5f;
		}
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowMaskedSplitQuad");
		_uploads->Flush();

		const Span<const std::byte> maskPs{ _shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest") };
		MeshMaterialBinding withShadow{ MakeDefaultBinding() };
		withShadow.masked = true;
		withShadow.visBufferMaskPipeline = _materialShaders->GetOrCreate("shadow-split-test", maskPs, MaterialVertexPath::VisBufferMask);
		withShadow.meshletShadowMaskPipeline = _materialShaders->GetOrCreate("shadow-split-test", maskPs, MaterialVertexPath::MeshletShadowMask);
		ASSERT_TRUE(withShadow.meshletShadowMaskPipeline.IsValid());
		MeshMaterialBinding withoutShadow{ withShadow };
		withoutShadow.meshletShadowMaskPipeline = rhi::PipelineHandle{};

		// CPU: サブメッシュ単位の packet。
		const auto packets = [&](const MeshMaterialBinding& binding, const DrawListTag tag)
		{
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, Matrix44f::Identity) };
			RenderView view{};
			view.SetDimensions(64, 64);
			DrawListMask mask{};
			mask.Set(DrawListTags::ShadowDepth);
			mask.Set(DrawListTags::ShadowDistance);
			view.SetDrawListMask(mask);
			view.SetMeshletShadowSkip(true);
			meshes.CollectDrawPackets(view);
			const size_t count{ view.GetDrawPacketCount(tag) };
			meshes.ReleaseMesh(handle);
			return count;
		};
		EXPECT_EQ(packets(MakeDefaultBinding(), DrawListTags::ShadowDepth), 0u) << "不透明はメッシュレット影が描く";
		EXPECT_EQ(packets(withShadow, DrawListTags::ShadowDepth), 0u) << "影 PSO のある Masked を従来経路でも描いている(二重)";
		EXPECT_EQ(packets(withoutShadow, DrawListTags::ShadowDepth), 1u) << "影 PSO の無い Masked の影を誰も描かない";
		EXPECT_EQ(packets(withShadow, DrawListTags::ShadowDistance), 1u) << "ポイントライトの距離マップで Masked が欠ける";
		EXPECT_EQ(packets(withoutShadow, DrawListTags::ShadowDistance), 1u);

		// GPU: 同じソースの新旧が混在しても、影 PSO のある方だけを描く。
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		const rhi::BufferHandle params{ CreateShadowMaskParams(*_device, 0.0f, 0.0f) };
		const MeshletShadowMaterialInputs material{ .materialBufferSrv = _device->GetSrvIndex(params), .timeSeconds = 0.0f };
		const Matrix44f left{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -0.75f, 0.0f, 0.0f }) };
		const Matrix44f right{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.75f, 0.0f, 0.0f }) };
		const auto countBoth = [&](const bool shadowFirst)
		{
			MeshFeature meshes{ *_device };
			const MeshHandle a{ meshes.AcquireMesh(_resource, { shadowFirst ? withShadow : withoutShadow }, shadowFirst ? left : right) };
			const MeshHandle b{ meshes.AcquireMesh(_resource, { shadowFirst ? withoutShadow : withShadow }, shadowFirst ? right : left) };
			// 不透明のクアッドも 1 つ置く(ビンに入らないこと)。
			const MeshHandle c{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 1.25f, 0.0f })) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			std::vector<uint32_t> binCounts{};
			const uint32_t written{ harness.CountWritten(scene, material, &binCounts) };
			uint32_t binned{ 0 };
			for (const uint32_t count : binCounts)
			{
				binned += count;
			}
			// Masked のクラスタは 2 つ(影 PSO の有無で別バケット)。ビン分けはバケットの影 PSO を見ない(描かないビンは起動されない)。
			EXPECT_EQ(binned, 2u) << "ビンに入ったクラスタの数が Masked のクラスタ数と違う(不透明が混ざった / 漏れた)";
			meshes.ReleaseMesh(c);
			meshes.ReleaseMesh(a);
			meshes.ReleaseMesh(b);
			return written;
		};
		// 期待値 = 影 PSO のある Masked(左)+ 不透明(上)だけを置いたときの画素数。
		MeshFeature single{ *_device };
		const MeshHandle singleHandle{ single.AcquireMesh(_resource, { withShadow }, left) };
		const MeshHandle singleOpaque{ single.AcquireMesh(_resource, { MakeDefaultBinding() },
			Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 1.25f, 0.0f })) };
		MeshletScene singleScene{ *_device };
		singleScene.Update(single);
		const uint32_t expected{ harness.CountWritten(singleScene, material) };
		single.ReleaseMesh(singleHandle);
		single.ReleaseMesh(singleOpaque);
		ASSERT_GT(expected, 32u);
		EXPECT_EQ(countBoth(/*shadowFirst*/ true), expected) << "影 PSO の無い binding が後から来て、ある方の影を消した";
		EXPECT_EQ(countBoth(/*shadowFirst*/ false), expected) << "影 PSO のある binding が後から来て、無い方まで GPU で描いた(二重)";
		_device->DestroyBuffer(params);
	}

	/**
	* 影の不透明のビン(Docs/Design/ShadowOpaqueBins.md): 片面 / 両面のビンを 1 回ずつ起動した深度が、従来の全体 2 回の起動とバイト一致し、
	* 並べたリストには HW 担当の不透明の slot がちょうど 1 回ずつ正しいビン(片面 / 両面)に入る(SW 担当は入らない)。
	* 場面: 起伏グリッド 4 枚 = A 片面・表 / B 片面・裏(影を落とさない)/ C 両面・裏(影を落とす)/ D 鏡映の片面・表。
	* C と B は小さく(SW 有効時は SW 担当になりやすい)、A と D は大きい(HW 担当)。SW ラスタの有効・無効の両方。
	* Masked のクアッド 2 枚(E = 影の PSO あり / F = 影の PSO 無し)も混ぜ、不透明のビンに入らず Masked のビンに入ることを確かめる。
	*/
	TEST_F(MeshletVisBufferTest, ShadowOpaqueBinsMatchWholeListDispatch)
	{
		RenderMeshData meshData{ MakeBumpyGrid(24) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowOpaqueBinsGrid");
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };

		MeshFeature meshes{ *_device };
		MeshMaterialBinding singleSided{ MakeDefaultBinding() };
		MeshMaterialBinding twoSided{ MakeDefaultBinding() };
		twoSided.twoSided = true;
		const auto place = [&](const MeshMaterialBinding& binding, const float scale, const Vector3f& position, const bool flip,
			const bool mirrored)
		{
			return meshes.AcquireMesh(_resource, { binding }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ mirrored ? -scale : scale, scale, scale }, flip ? Quaternion::FromRotationY(Math::Pi) : Quaternion::Identity, position));
		};
		// インスタンス番号 = 取得順(A=0, B=1, C=2, D=3)。両面は C だけ。
		const MeshHandle a{ place(singleSided, 0.6f, Vector3f{ -0.9f, 0.9f, 0.0f }, false, false) };
		const MeshHandle b{ place(singleSided, 0.25f, Vector3f{ 0.9f, 0.9f, 0.0f }, true, false) };
		const MeshHandle c{ place(twoSided, 0.25f, Vector3f{ -0.9f, -0.9f, 0.0f }, true, false) };
		const MeshHandle d{ place(singleSided, 0.6f, Vector3f{ 0.9f, -0.9f, 0.0f }, false, true) };
		// Masked(UV を持つクアッド。マスクは uv.x >= 0.5 を残す検証材)。E = 影の PSO あり(4)/ F = 影の PSO 無し(5)。
		RenderMeshData quadData{ MakeQuadMesh() };
		for (StaticMeshVertex& v : quadData.vertices)
		{
			v.uv[0] = v.position[0] + 0.5f;
			v.uv[1] = v.position[1] + 0.5f;
		}
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"ShadowOpaqueBinsMaskedQuad") };
		_uploads->Flush();
		const Span<const std::byte> maskPs{ _shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest") };
		MeshMaterialBinding masked{ MakeDefaultBinding() };
		masked.masked = true;
		masked.visBufferMaskPipeline = _materialShaders->GetOrCreate("shadow-opaque-bins-masked", maskPs, MaterialVertexPath::VisBufferMask);
		masked.meshletShadowMaskPipeline = _materialShaders->GetOrCreate("shadow-opaque-bins-masked", maskPs, MaterialVertexPath::MeshletShadowMask);
		MeshMaterialBinding maskedNoShadowPso{ masked };
		maskedNoShadowPso.meshletShadowMaskPipeline = rhi::PipelineHandle{};
		const MeshHandle e{ meshes.AcquireMesh(quadResource, { masked }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.6f, 0.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f })) };
		const MeshHandle f{ meshes.AcquireMesh(quadResource, { maskedNoShadowPso }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.5f, 0.5f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 1.5f, 0.0f })) };
		const rhi::BufferHandle params{ CreateShadowMaskParams(*_device, 0.0f, 0.0f) };
		const MeshletShadowMaterialInputs material{ .materialBufferSrv = _device->GetSrvIndex(params), .timeSeconds = 0.0f };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_TRUE(scene.HasTwoSidedBuckets()) << "前提: 両面のバケットがある(不透明のビンを作る条件)";
		constexpr uint32_t kTwoSidedInstance{ 2 };
		const auto isMaskedInstance = [](const uint32_t instance) { return instance == 4u || instance == 5u; };

		for (const bool swRaster : { false, true })
		{
			SCOPED_TRACE(swRaster ? "sw raster" : "hw only");
			constexpr float kSwThreshold{ 4.0f }; // 投影半径(影テクセル)がこれ未満 = SW 担当(小さい B と C のクラスタ ≈ 2.3 が SW・大きい A と D ≈ 5.4 が HW)
			MeshletShadowMaskedHarness::BinReadback readback{};
			const std::vector<float> binned{ harness.RenderDepth(scene, material, swRaster, nullptr,
				/*opaqueBins*/ true, &readback, kSwThreshold) };
			const std::vector<float> whole{ harness.RenderDepth(scene, material, swRaster, nullptr,
				/*opaqueBins*/ false, nullptr, kSwThreshold) };
			ASSERT_EQ(binned.size(), whole.size());
			uint32_t covered{ 0 };
			for (const float depth : whole)
			{
				covered += depth < 1.0f ? 1u : 0u;
			}
			ASSERT_GT(covered, 100u) << "前提: 影が描かれていない";
			EXPECT_EQ(0, std::memcmp(binned.data(), whole.data(), binned.size() * sizeof(float)))
				<< "不透明のビンの起動の深度が従来の全体 2 回の起動と違う(二重描画・欠け・片面 / 両面の取り違え)";

			// 並べたリスト: HW 担当の不透明の slot がちょうど 1 回ずつ、正しいビンに入る。
			ASSERT_NE(readback.opaqueBinBase, 0xFFFFFFFFu) << "前提: 不透明のビンが作られていない";
			ASSERT_GE(readback.ranges.size(), (readback.opaqueBinBase + 2u) * 2u);
			ASSERT_GT(readback.live, 0u);
			if (swRaster)
			{
				ASSERT_GT(readback.hwCount, 0u) << "前提: HW 担当がある";
				ASSERT_LT(readback.hwCount, readback.live) << "前提: SW 担当がある(SW 区画の除外を確かめる)";
			}
			std::vector<uint32_t> seen(readback.live, 0u);
			for (uint32_t b2 = 0; b2 < 2u; ++b2)
			{
				const uint32_t offset{ readback.ranges[(readback.opaqueBinBase + b2) * 2u] };
				const uint32_t count{ readback.ranges[(readback.opaqueBinBase + b2) * 2u + 1u] };
				ASSERT_LE(offset + count, static_cast<uint32_t>(readback.binned.size()));
				for (uint32_t i = 0; i < count; ++i)
				{
					const uint32_t slot{ readback.binned[offset + i] };
					ASSERT_LT(slot, readback.hwCount) << "SW 担当・空き・範囲外の slot が不透明のビンに入った";
					++seen[slot];
					const bool slotTwoSided{ readback.visibleInstance[slot] == kTwoSidedInstance };
					EXPECT_EQ(slotTwoSided, b2 == 1u) << "片面 / 両面のビンの取り違え(slot " << slot << ")";
				}
			}
			uint32_t maskedLive{ 0 };
			for (uint32_t slot = 0; slot < readback.live; ++slot)
			{
				const bool maskedSlot{ isMaskedInstance(readback.visibleInstance[slot]) };
				maskedLive += maskedSlot ? 1u : 0u;
				EXPECT_EQ(seen[slot], (slot < readback.hwCount && !maskedSlot) ? 1u : 0u) << "slot " << slot << " が不透明のビンに "
					<< seen[slot] << " 回入った(HW 担当の不透明はちょうど 1 回、SW 担当と Masked は 0 回)";
			}
			// Masked のビン(不透明のビンより前)の合計 = Masked の生存クラスタ数(影の PSO の無い F も分類はされる。起動は Dispatch が飛ばす)。
			uint32_t maskedBinned{ 0 };
			for (uint32_t bin = 0; bin < readback.opaqueBinBase; ++bin)
			{
				maskedBinned += readback.ranges[bin * 2u + 1u];
			}
			ASSERT_GT(maskedLive, 0u) << "前提: Masked のクラスタが生き残っている";
			EXPECT_EQ(maskedBinned, maskedLive) << "Masked のクラスタが Masked のビンに入っていない / 余計に入った";
		}
		meshes.ReleaseMesh(f);
		meshes.ReleaseMesh(e);
		quadResource.Destroy(*_device);
		_device->DestroyBuffer(params);
		meshes.ReleaseMesh(d);
		meshes.ReleaseMesh(c);
		meshes.ReleaseMesh(b);
		meshes.ReleaseMesh(a);
	}

	/**
	* 影の SW ラスタ(r.Shadow.Meshlet.SwRaster。Docs/Design/MeshletShadowMasked.md §3.7)が HW の深度 PSO と同じ影を描く:
	* 起伏のあるグリッド(64×64 画素に小さい三角形が多い)を、通常・鏡映(片面の裏表の判定)・両面(裏から照らす)で HW と SW の両方で描き、
	* 被覆が一致し(top-left 規則・同じ固定小数点)、深度の差が深度バイアスの近似の範囲に収まること。
	* 片面を裏から照らす場合(通常・鏡映)は HW も SW も何も描かないこと(SW が片面の裏を反転して描く誤りを検出する)。
	* SW は 64bit アトミックを使わない(32bit の最小値)ので、64bit 非対応の GPU でも走る。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowSwRasterMatchesHw)
	{
		RenderMeshData meshData{ MakeBumpyGrid(24) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowSwGrid");
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };

		struct Case
		{
			const char* name;
			bool mirrored;
			bool twoSided;
			bool flip; // 裏から照らす(両面だけが影を落とす向き)
			bool expectCovered;
		};
		for (const Case c : { Case{ "front", false, false, false, true }, Case{ "mirrored", true, false, false, true },
			Case{ "two-sided back", false, true, true, true }, Case{ "single-sided back", false, false, true, false },
			Case{ "mirrored single-sided back", true, false, true, false } })
		{
			SCOPED_TRACE(c.name);
			MeshMaterialBinding binding{ MakeDefaultBinding() };
			binding.twoSided = c.twoSided;
			// 裏から照らす = メッシュを Y 軸で 180° 回す(ライトは固定)。
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ c.mirrored ? -1.0f : 1.0f, 1.0f, 1.0f },
				c.flip ? Quaternion::FromRotationY(Math::Pi) : Quaternion::Identity, Vector3f::Zero) };
			MeshFeature meshes{ *_device };
			const MeshHandle handle{ meshes.AcquireMesh(_resource, { binding }, transform) };
			MeshletScene scene{ *_device };
			scene.Update(meshes);
			const std::vector<float> hw{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ false) };
			MeshletShadowMaskedHarness::BinReadback partition{};
			const std::vector<float> sw{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
				nullptr, true, &partition) };
			// 1 グループ 1 クラスタ分の起動(余分な sub はシェーダが区画の数で無効にする)でも同じ深度 = グループへの割り当てと
			// 端数の判定がクラスタを落とさず・重ねず・区画の外を描かない。
			const std::vector<float> swOnePerGroup{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
				nullptr, true, nullptr, 1.0e9f, /*swClustersPerGroup*/ 1) };
			// スキャンライン版(r.Shadow.Meshlet.SwRaster.Scanline)は矩形版とビット一致 = 下の HW との比較もそのまま成り立つ。
			const std::vector<float> swScanline{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
				nullptr, true, nullptr, 1.0e9f, kShadowSwClustersPerGroup, nullptr, false, /*swScanline*/ true) };
			meshes.ReleaseMesh(handle);
			ASSERT_EQ(sw.size(), swScanline.size());
			EXPECT_EQ(0, std::memcmp(sw.data(), swScanline.data(), sw.size() * sizeof(float))) << "影の SW のスキャンライン版が矩形版と違う";
			const uint32_t swCount{ partition.live - partition.hwCount };
			ASSERT_GT(swCount, kShadowSwClustersPerGroup) << "前提: SW 担当が 1 グループより多い";
			ASSERT_NE(swCount % kShadowSwClustersPerGroup, 0u) << "前提: 最後のグループに端数がある(sub の有効判定を通す)";
			ASSERT_EQ(sw.size(), swOnePerGroup.size());
			EXPECT_EQ(0, std::memcmp(sw.data(), swOnePerGroup.data(), sw.size() * sizeof(float)))
				<< "SW の深度が起動の形(1 グループのクラスタ数)で変わった";
			ASSERT_EQ(hw.size(), sw.size());
			uint32_t hwCovered{ 0 };
			uint32_t swCovered{ 0 };
			uint32_t coverageMismatch{ 0 };
			float maxDepthDiff{ 0.0f };
			for (size_t i = 0; i < hw.size(); ++i)
			{
				const bool hwIn{ hw[i] < 1.0f };
				const bool swIn{ sw[i] < 1.0f };
				hwCovered += hwIn ? 1u : 0u;
				swCovered += swIn ? 1u : 0u;
				if (hwIn != swIn)
				{
					++coverageMismatch;
				}
				else if (hwIn)
				{
					maxDepthDiff = (std::max)(maxDepthDiff, std::abs(hw[i] - sw[i]));
				}
			}
			if (c.expectCovered)
			{
				ASSERT_GT(hwCovered, 400u) << "HW が影を描いていない(前提が壊れている)";
			}
			else
			{
				EXPECT_EQ(hwCovered, 0u) << "HW が片面の裏から影を落とした";
				EXPECT_EQ(swCovered, 0u) << "SW が片面の裏から影を落とした(表裏の判定・両面の反転の誤り)";
			}
			EXPECT_EQ(coverageMismatch, 0u) << "SW と HW の被覆が違う(面の向き・top-left 規則・投影のずれ)";
			EXPECT_LT(maxDepthDiff, 2.0e-5f) << "SW と HW の深度(バイアス込み)が違う";

			// 順序なしのスロット確保(CSM の既定)でも影マップの深度はビット一致(深度だけ = 順序に依らない)。
			if (c.expectCovered)
			{
				const auto unordered = [](MeshletCullViewParams& view) { view.unorderedSlots = true; };
				MeshFeature meshes2{ *_device };
				const MeshHandle handle2{ meshes2.AcquireMesh(_resource, { binding }, transform) };
				MeshletScene scene2{ *_device };
				scene2.Update(meshes2);
				const std::vector<float> hwUnordered{ harness.RenderDepth(scene2, MeshletShadowMaterialInputs{}, /*swRaster*/ false,
					nullptr, true, nullptr, 1.0e9f, kShadowSwClustersPerGroup, unordered) };
				const std::vector<float> swUnordered{ harness.RenderDepth(scene2, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
					nullptr, true, nullptr, 1.0e9f, kShadowSwClustersPerGroup, unordered) };
				meshes2.ReleaseMesh(handle2);
				EXPECT_EQ(0, std::memcmp(hw.data(), hwUnordered.data(), hw.size() * sizeof(float))) << "順序なしで HW の影が変わった";
				EXPECT_EQ(0, std::memcmp(sw.data(), swUnordered.data(), sw.size() * sizeof(float))) << "順序なしで SW の影が変わった";
			}
		}
	}

	/**
	* 影の SW ラスタ(1 グループ kShadowSwClustersPerGroup クラスタ)は **SW 区画の数より後ろのエントリを描かない**。
	* 1 回目に全クラスタを描いて可視リストを埋め(使い回されるバッファに古いエントリが残る)、2 回目は視錐台を半分に狭めて
	* 生存数を減らす。最後のグループの余った sub が区画の外(= 1 回目の古いエントリ。2 回目は視錐台の外のクラスタ)を描くと、
	* 同じ視錐台の HW より影が広がる。
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowSwRasterIgnoresStaleListTail)
	{
		RenderMeshData meshData{ MakeBumpyGrid(64) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowSwStaleTail");
		// 1 クラスタのクアッドを残る側に足す(格子のクラスタは 4 つずつの列に並び、切っても SW 担当が 4 の倍数になりやすい)。
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"ShadowSwStaleTailQuad") };
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		const MeshHandle quad{ meshes.AcquireMesh(quadResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.4f, 0.4f, 1.0f }, Quaternion::Identity, Vector3f{ -2.0f, -2.0f, 0.4f })) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		// 視錐台の 1 枚を斜めの面 0.8x + 0.6y <= -1(内向きの法線)に替えて、格子の番号の若い側の角だけを残す。区画の後ろに
		// 残る 1 回目のエントリ(格子の中ほど以降)は 2 回目の視錐台の外 = 描けば HW より影が広がる
		// (軸に沿った面だとクラスタの列で切れて SW 担当が 4 の倍数になり、余った sub が出ない)。
		const auto halfView = [](MeshletCullViewParams& view)
		{
			view.frustumPlanes[0][0] = -0.8f;
			view.frustumPlanes[0][1] = -0.6f;
			view.frustumPlanes[0][2] = 0.0f;
			view.frustumPlanes[0][3] = -1.0f;
		};
		// 旧版(32 レーンで 1 クラスタ)と wave 詰め版(r.Shadow.Meshlet.SwRaster.WavePack)の両方。
		for (const bool wavePack : { false, true })
		{
			MeshletShadowMaskedHarness::BinReadback full{};
			(void)harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true, nullptr, true, &full);
			MeshletShadowMaskedHarness::BinReadback half{};
			const std::vector<float> sw{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
				nullptr, true, &half, 1.0e9f, kShadowSwClustersPerGroup, halfView, wavePack) };
			const std::vector<float> hw{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ false,
				nullptr, true, nullptr, 1.0e9f, kShadowSwClustersPerGroup, halfView) };

			const uint32_t swCount{ half.live - half.hwCount };
			std::printf("[swstaletail] 1 回目の生存 %u / 2 回目の生存 %u(SW 担当 %u)\n", full.live, half.live, swCount);
			ASSERT_LT(half.live, full.live) << "前提: 2 回目の視錐台がクラスタを落としている";
			ASSERT_GT(swCount, 0u);
			ASSERT_NE(swCount % kShadowSwClustersPerGroup, 0u) << "前提: 最後のグループに余った sub がある";
			ASSERT_EQ(sw.size(), hw.size());
			uint32_t hwCovered{ 0 };
			uint32_t extra{ 0 };
			uint32_t missing{ 0 };
			for (size_t i = 0; i < hw.size(); ++i)
			{
				const bool hwIn{ hw[i] < 1.0f };
				const bool swIn{ sw[i] < 1.0f };
				hwCovered += hwIn ? 1u : 0u;
				extra += (swIn && !hwIn) ? 1u : 0u;
				missing += (hwIn && !swIn) ? 1u : 0u;
			}
			ASSERT_GT(hwCovered, 100u) << "前提: 半分の視錐台でも影がある";
			EXPECT_EQ(extra, 0u) << "SW が区画の外(古いエントリ)のクラスタを描いた(wavePack " << wavePack << ")";
			EXPECT_EQ(missing, 0u) << "SW が区画の中のクラスタを落とした(wavePack " << wavePack << ")";
		}
		meshes.ReleaseMesh(quad);
		meshes.ReleaseMesh(handle);
		_device->WaitIdle();
		quadResource.Destroy(*_device);
	}

	/**
	* **影の SW ラスタの wave 詰め**(`r.Shadow.Meshlet.SwRaster.WavePack`。Docs/Design/RenderPipeline.md §2-1-l)は旧版(32 レーンで 1 クラスタ)と
	* 合成後の影マップがビット一致する(タイルの印の範囲・深度の両方が合成に出る)。三角形の数が 1・2・17・31・32・33・63・64・65・96・127・128 の
	* クラスタを混ぜた格子を、大きさ・鏡映・両面(裏向き)を変えて置く。最後のグループが端数になる数にする。
	*/
	TEST_F(MeshletVisBufferTest, ShadowSwRasterWavePackMatchesPerClusterKernel)
	{
		const std::vector<uint32_t> counts{ 1, 31, 32, 33, 64, 96, 128, 2, 63, 65, 127, 17 };
		RenderMeshData gridData{ MakeSizedClusterGrid(48, counts) };
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"ShadowSwWavePackGrid");
		RenderMeshData quadData{ MakeQuadMesh() }; // 1 クラスタ(SW 担当の数を 4 の倍数からずらす)
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"ShadowSwWavePackQuad") };
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		MeshFeature meshes{ *_device };
		MeshMaterialBinding twoSided{ MakeDefaultBinding() };
		twoSided.twoSided = true;
		std::vector<MeshHandle> handles{};
		const auto add = [&](const MeshMaterialBinding& binding, const Vector3f scale, const Quaternion rotation, const Vector3f position)
		{
			handles.push_back(meshes.AcquireMesh(_resource, { binding }, Matrix44f::FromScaleRotationTranslation(scale, rotation, position)));
		};
		add(MakeDefaultBinding(), Vector3f{ 0.4f, 0.4f, 0.4f }, Quaternion::Identity, Vector3f{ -1.0f, -1.0f, 1.0f });
		add(MakeDefaultBinding(), Vector3f{ -0.4f, 0.4f, 0.4f }, Quaternion::Identity, Vector3f{ 1.0f, -1.0f, 1.5f }); // 鏡映
		add(twoSided, Vector3f{ 0.4f, 0.4f, 0.4f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ -1.0f, 1.0f, 2.0f }); // 両面の裏
		add(MakeDefaultBinding(), Vector3f{ 0.3f, 0.3f, 0.3f }, Quaternion::FromRotationX(0.9f), Vector3f{ 1.0f, 1.0f, 2.5f });
		add(MakeDefaultBinding(), Vector3f{ 0.1f, 0.1f, 0.1f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.5f });
		handles.push_back(meshes.AcquireMesh(quadResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.3f, 0.3f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 1.5f, 0.2f })));
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletShadowMaskedHarness::BinReadback oldReadback{};
		const std::vector<float> oldDepth{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
			nullptr, true, &oldReadback, 1.0e9f, kShadowSwClustersPerGroup, nullptr, /*swWavePack*/ false) };
		MeshletShadowMaskedHarness::BinReadback newReadback{};
		const std::vector<float> newDepth{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
			nullptr, true, &newReadback, 1.0e9f, kShadowSwClustersPerGroup, nullptr, /*swWavePack*/ true) };
		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		quadResource.Destroy(*_device);

		const uint32_t swCount{ oldReadback.live - oldReadback.hwCount };
		std::printf("[shadowswwavepack] 生存 %u(SW 担当 %u)\n", oldReadback.live, swCount);
		ASSERT_GT(swCount, 4u * kShadowSwClustersPerGroup) << "前提: SW 担当が複数グループ";
		ASSERT_NE(swCount % kShadowSwClustersPerGroup, 0u) << "前提: 最後のグループが端数";
		ASSERT_EQ(oldReadback.live, newReadback.live);
		ASSERT_EQ(oldDepth.size(), newDepth.size());
		uint32_t covered{ 0 };
		uint32_t mismatch{ 0 };
		for (size_t i = 0; i < oldDepth.size(); ++i)
		{
			covered += oldDepth[i] < 1.0f ? 1u : 0u;
			uint32_t a{ 0 };
			uint32_t b{ 0 };
			std::memcpy(&a, &oldDepth[i], 4);
			std::memcpy(&b, &newDepth[i], 4);
			mismatch += a != b ? 1u : 0u;
		}
		ASSERT_GT(covered, oldDepth.size() / 4) << "前提: SW の影が影マップの 1/4 以上を覆う";
		EXPECT_EQ(mismatch, 0u) << "影の SW ラスタの wave 詰めと旧版で影マップがビット一致しない";
	}

	/**
	* **影の SW ラスタのスキャンライン版**(`r.Shadow.Meshlet.SwRaster.Scanline`。Docs/Design/RenderPipeline.md §2-1-l)は矩形版と合成後の
	* 影マップがビット一致し、HW と被覆が一致する。64×64 の影マップ(1 単位 = 16 テクセル)に、x 幅 5〜50 テクセルの三角形(クアッド 0.4〜3 倍)・
	* 辺が 64 テクセルを超える三角形(5 倍 = 矩形版へ戻る)・三角形の数を混ぜた格子(鏡映・両面の裏・傾けた面)を置く。
	*/
	TEST_F(MeshletVisBufferTest, ShadowSwRasterScanlineMatchesRectKernel)
	{
		const std::vector<uint32_t> counts{ 1, 31, 32, 33, 64, 96, 128, 2, 63, 65, 127, 17 };
		RenderMeshData gridData{ MakeSizedClusterGrid(12, counts) };
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"ShadowSwScanlineGrid");
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"ShadowSwScanlineQuad") };
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		MeshFeature meshes{ *_device };
		MeshMaterialBinding twoSided{ MakeDefaultBinding() };
		twoSided.twoSided = true;
		std::vector<MeshHandle> handles{};
		const auto add = [&](StaticMeshRenderResource& resource, const MeshMaterialBinding& binding, const Vector3f scale,
			const Quaternion rotation, const Vector3f position)
		{
			handles.push_back(meshes.AcquireMesh(resource, { binding }, Matrix44f::FromScaleRotationTranslation(scale, rotation, position)));
		};
		add(_resource, MakeDefaultBinding(), Vector3f{ 1.2f, 1.2f, 1.2f }, Quaternion::Identity, Vector3f{ -0.9f, -0.9f, 1.0f });
		add(_resource, MakeDefaultBinding(), Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::FromRotationZ(0.3f), Vector3f{ 0.9f, -0.9f, 1.5f }); // 鏡映
		add(_resource, twoSided, Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ -0.9f, 0.9f, 2.0f }); // 両面の裏
		add(_resource, MakeDefaultBinding(), Vector3f{ 0.8f, 0.8f, 0.8f }, Quaternion::FromRotationX(0.9f), Vector3f{ 0.9f, 0.9f, 2.5f });
		add(quadResource, MakeDefaultBinding(), Vector3f{ 0.4f, 0.3f, 1.0f }, Quaternion::FromRotationZ(0.2f), Vector3f{ 0.0f, 0.0f, 0.3f });
		add(quadResource, MakeDefaultBinding(), Vector3f{ 1.5f, 0.6f, 1.0f }, Quaternion::FromRotationZ(-0.4f), Vector3f{ 0.2f, 1.3f, 0.4f });
		add(quadResource, MakeDefaultBinding(), Vector3f{ 3.0f, 2.0f, 1.0f }, Quaternion::FromRotationZ(0.7f), Vector3f{ 0.0f, 0.0f, 3.0f });
		add(quadResource, MakeDefaultBinding(), Vector3f{ 5.0f, 5.0f, 1.0f }, Quaternion::FromRotationZ(0.1f), Vector3f{ 0.0f, 0.0f, 4.0f }); // 辺 64 テクセル超
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletShadowMaskedHarness::BinReadback rectReadback{};
		std::array<uint32_t, 2> rectLoops{};
		std::array<uint32_t, 2> scanLoops{};
		const std::vector<float> rectDepth{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
			nullptr, true, &rectReadback, 1.0e9f, kShadowSwClustersPerGroup, nullptr, false, /*swScanline*/ false, &rectLoops) };
		const std::vector<float> scanDepth{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ true,
			nullptr, true, nullptr, 1.0e9f, kShadowSwClustersPerGroup, nullptr, false, /*swScanline*/ true, &scanLoops) };
		const std::vector<float> hwDepth{ harness.RenderDepth(scene, MeshletShadowMaterialInputs{}, /*swRaster*/ false) };
		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->WaitIdle();
		quadResource.Destroy(*_device);

		ASSERT_GT(rectReadback.live - rectReadback.hwCount, 8u) << "前提: SW 担当が複数グループ";
		ASSERT_EQ(rectDepth.size(), scanDepth.size());
		ASSERT_EQ(rectDepth.size(), hwDepth.size());
		uint32_t covered{ 0 };
		uint32_t mismatch{ 0 };
		uint32_t hwCoverageMismatch{ 0 };
		for (size_t i = 0; i < rectDepth.size(); ++i)
		{
			covered += rectDepth[i] < 1.0f ? 1u : 0u;
			mismatch += std::memcmp(&rectDepth[i], &scanDepth[i], 4) != 0 ? 1u : 0u;
			hwCoverageMismatch += (hwDepth[i] < 1.0f) != (scanDepth[i] < 1.0f) ? 1u : 0u;
		}
		std::printf("[shadowswscanline] SW 担当 %u・被覆 %u / %zu・矩形版との差 %u・HW との被覆の差 %u\n",
			rectReadback.live - rectReadback.hwCount, covered, rectDepth.size(), mismatch, hwCoverageMismatch);
		ASSERT_GT(covered, rectDepth.size() / 2) << "前提: SW の影が影マップの半分以上を覆う";
		// スキャンライン版が実際に選ばれた(検証用カウンタ = 描いたループ {スキャンライン版, 矩形版})。
		std::printf("[shadowswscanline] 描いたループ: 矩形版 {%u, %u} / スキャンライン版 {%u, %u}\n", rectLoops[0], rectLoops[1], scanLoops[0], scanLoops[1]);
		EXPECT_EQ(rectLoops[0], 0u) << "矩形版のエントリがスキャンラインのループを通った";
		// 幅のある三角形 = 64 テクセル以内のクアッド 3 枚 × 2(格子の三角形は x 幅 5 テクセル未満)。辺 64 テクセル超のクアッドの 2 枚は矩形版。
		EXPECT_GE(scanLoops[0], 6u) << "幅のある三角形(クアッド)がスキャンライン版で描かれていない(wave の選択)";
		EXPECT_GE(scanLoops[1], 2u) << "辺 64 テクセル超の三角形が矩形版へ戻っていない";
		EXPECT_EQ(scanLoops[0] + scanLoops[1], rectLoops[1]) << "描いた三角形の数が版で違う";
		EXPECT_EQ(mismatch, 0u) << "影の SW ラスタのスキャンライン版と矩形版で影マップがビット一致しない";
		EXPECT_EQ(hwCoverageMismatch, 0u) << "影の SW ラスタのスキャンライン版と HW で被覆が違う";
	}

	/**
	* 影の SW 深度を全カスケードで 1 枚にする(Docs/Design/ShadowSwRasterSpeedup.md §5): 印の立ったタイルだけを合成し、合成が SW 深度を、
	* 一覧のパスが印を空に戻す。1 つのグラフで 3 ビュー(A = 全体・B = 斜めに半分・C = 全部 HW = SW 0 件)を 1 枚の SW 深度で順に描き、
	* - 全ビューの後の SW 深度が全部クリア値・印が全部 0(戻し忘れは影の比較だけでは discard や別タイルに隠れるので直接見る)
	* - 各ビューの影マップが、そのビューを単独で描いたものとビット一致(前のビューの SW 深度が漏れない)
	* - A の被覆 = C(全部 HW)の被覆、深度差 < 2e-5(高さ 72 = 端のタイルが半分だけ画面に入る。タイルの印・四角形の欠け)
	* - C の合成は 0 枚、A は 1 枚以上
	*/
	TEST_F(MeshletVisBufferTest, MeshletShadowSwSharedTargetMergesTilesAndResets)
	{
		RenderMeshData meshData{ MakeBumpyGrid(64) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ShadowSwSharedGrid");
		_uploads->Flush();
		const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		constexpr uint32_t kWidth{ 64 };
		constexpr uint32_t kHeight{ 72 }; // 32 の倍数でない = 下端のタイルは半分だけ画面に入る(行の 256 バイト揃えは幅 64 で保つ)
		const auto diagonal = [](MeshletCullViewParams& view)
		{
			view.frustumPlanes[0][0] = -0.8f;
			view.frustumPlanes[0][1] = -0.6f;
			view.frustumPlanes[0][2] = 0.0f;
			view.frustumPlanes[0][3] = -0.3f;
		};
		using SharedSwView = MeshletShadowMaskedHarness::SharedSwView;
		const SharedSwView viewA{ nullptr, 1.0e9f };
		const SharedSwView viewB{ diagonal, 1.0e9f };
		const SharedSwView viewC{ nullptr, 1.0e-4f }; // 区画は作るが SW 担当は 0 件
		const SharedSwView viewD{ nullptr, 1.0e9f, 0.0f }; // 影マップを 0 でクリア = 合成の画素が全部深度テストに落ちる(それでも空に戻す)
		const SharedSwView shared[4]{ viewA, viewB, viewC, viewD };
		const MeshletShadowMaskedHarness::SharedSwResult all{ harness.RenderSharedSw(scene, Span<const SharedSwView>{ shared, 4 }, kWidth, kHeight) };
		// 本番の CPU フィットの経路と同じく SW 側を async compute へ(共有の SW 深度がキューを往復する)。結果は同じであること。
		const MeshletShadowMaskedHarness::SharedSwResult allAsync{ harness.RenderSharedSw(scene, Span<const SharedSwView>{ shared, 4 },
			kWidth, kHeight, /*asyncCompute*/ true) };
		const MeshletShadowMaskedHarness::SharedSwResult aloneB{ harness.RenderSharedSw(scene, Span<const SharedSwView>{ &viewB, 1 }, kWidth, kHeight) };
		const MeshletShadowMaskedHarness::SharedSwResult aloneC{ harness.RenderSharedSw(scene, Span<const SharedSwView>{ &viewC, 1 }, kWidth, kHeight) };
		meshes.ReleaseMesh(handle);

		ASSERT_EQ(all.maps.size(), 4u);
		ASSERT_EQ(allAsync.maps.size(), 4u);
		EXPECT_EQ(all.tilesX, 2u);
		EXPECT_EQ(all.tilesY, 3u);
		std::printf("[swshared] 合成したタイル A %u / B %u / C %u(全 %u)\n", all.mergeInstances[0], all.mergeInstances[1],
			all.mergeInstances[2], all.tilesX * all.tilesY);
		EXPECT_GT(all.mergeInstances[0], 0u);
		EXPECT_EQ(all.mergeInstances[2], 0u) << "SW が 0 件のビューが合成を描いた";
		EXPECT_EQ(all.mergeInstances[3], all.mergeInstances[0]) << "前提: D は A と同じ SW(深度テストに落ちるだけ)";

		uint32_t dirtyTexels{ 0 };
		for (const uint32_t bits : all.swDepth)
		{
			dirtyTexels += bits != 0x3F800000u ? 1u : 0u;
		}
		EXPECT_EQ(dirtyTexels, 0u) << "合成が SW 深度を空に戻していない";
		uint32_t dirtyMarks{ 0 };
		for (const uint32_t word : all.tileMarks)
		{
			dirtyMarks += word != 0 ? 1u : 0u;
		}
		EXPECT_EQ(dirtyMarks, 0u) << "一覧のパスが印を 0 に戻していない";
		for (size_t v = 0; v < 4; ++v)
		{
			EXPECT_EQ(0, std::memcmp(all.maps[v].data(), allAsync.maps[v].data(), all.maps[v].size() * sizeof(float)))
				<< "async compute の経路でビュー " << v << " の影マップが変わった";
		}
		EXPECT_EQ(allAsync.swDepth, all.swDepth) << "async compute の経路で SW 深度が空に戻っていない";
		EXPECT_EQ(allAsync.tileMarks, all.tileMarks);

		const size_t mapBytes{ size_t{ kWidth } * kHeight * sizeof(float) };
		EXPECT_EQ(0, std::memcmp(all.maps[1].data(), aloneB.maps[0].data(), mapBytes)) << "前のビューの SW 深度が B に漏れた";
		EXPECT_EQ(0, std::memcmp(all.maps[2].data(), aloneC.maps[0].data(), mapBytes)) << "前のビューの SW 深度が C に漏れた";

		const std::vector<float>& sw{ all.maps[0] };
		const std::vector<float>& hw{ aloneC.maps[0] };
		uint32_t hwCovered{ 0 };
		uint32_t mismatch{ 0 };
		uint32_t bottomRowCovered{ 0 };
		float maxDepthDiff{ 0.0f };
		for (size_t i = 0; i < hw.size(); ++i)
		{
			const bool hwIn{ hw[i] < 1.0f };
			const bool swIn{ sw[i] < 1.0f };
			hwCovered += hwIn ? 1u : 0u;
			bottomRowCovered += (swIn && i / kWidth >= 64) ? 1u : 0u;
			if (hwIn != swIn)
			{
				++mismatch;
			}
			else if (hwIn)
			{
				maxDepthDiff = (std::max)(maxDepthDiff, std::abs(hw[i] - sw[i]));
			}
		}
		ASSERT_GT(hwCovered, 1000u) << "前提: HW が影を描いている";
		EXPECT_GT(bottomRowCovered, 0u) << "前提: 半分だけ入る下端のタイルにも SW の影がある";
		EXPECT_EQ(mismatch, 0u) << "SW(タイル合成)と HW の被覆が違う";
		EXPECT_LT(maxDepthDiff, 2.0e-5f);

		// まばらな場面: クアッド 1 枚(三角形 2 枚)が 4 タイルにまたがる。格子では他の三角形がどのタイルにも印を立てるので、
		// 三角形の矩形より狭い印(1 タイルだけ)の誤りはここでしか出ない。
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		StaticMeshRenderResource quadResource{ StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"ShadowSwSharedQuad") };
		_uploads->Flush();
		const MeshHandle quad{ meshes.AcquireMesh(quadResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.6f, 1.6f, 1.0f }, Quaternion::Identity, Vector3f{ 0.1f, -0.1f, 0.0f })) };
		MeshletScene quadScene{ *_device };
		quadScene.Update(meshes);
		const MeshletShadowMaskedHarness::SharedSwResult quadSw{ harness.RenderSharedSw(quadScene, Span<const SharedSwView>{ &viewA, 1 }, kWidth, kHeight) };
		const MeshletShadowMaskedHarness::SharedSwResult quadHw{ harness.RenderSharedSw(quadScene, Span<const SharedSwView>{ &viewC, 1 }, kWidth, kHeight) };
		meshes.ReleaseMesh(quad);
		_device->WaitIdle();
		quadResource.Destroy(*_device);
		uint32_t quadCovered{ 0 };
		uint32_t quadMismatch{ 0 };
		uint32_t coveredMin[2]{ kWidth, kHeight };
		uint32_t coveredMax[2]{ 0, 0 };
		for (size_t i = 0; i < quadHw.maps[0].size(); ++i)
		{
			const bool hwIn{ quadHw.maps[0][i] < 1.0f };
			quadCovered += hwIn ? 1u : 0u;
			quadMismatch += hwIn != (quadSw.maps[0][i] < 1.0f) ? 1u : 0u;
			if (hwIn)
			{
				const uint32_t x{ static_cast<uint32_t>(i % kWidth) };
				const uint32_t y{ static_cast<uint32_t>(i / kWidth) };
				coveredMin[0] = (std::min)(coveredMin[0], x);
				coveredMin[1] = (std::min)(coveredMin[1], y);
				coveredMax[0] = (std::max)(coveredMax[0], x);
				coveredMax[1] = (std::max)(coveredMax[1], y);
			}
		}
		// 軸に沿ったクアッド = 頂点の包む矩形の中の画素中心 = 被覆した画素。合成するタイルはちょうどその矩形が触れるタイル
		// (空のタイルまで合成すると、画像は同じでも費用が戻る)。
		const uint32_t expectedTiles{ (coveredMax[0] / kShadowSwTileSize - coveredMin[0] / kShadowSwTileSize + 1)
			* (coveredMax[1] / kShadowSwTileSize - coveredMin[1] / kShadowSwTileSize + 1) };
		std::printf("[swshared] クアッド: 合成したタイル %u / HW の被覆 %u\n", quadSw.mergeInstances[0], quadCovered);
		ASSERT_GT(quadCovered, 400u) << "前提: クアッドの影がある";
		EXPECT_EQ(expectedTiles, 4u) << "前提: クアッドが 4 タイルにまたがる";
		EXPECT_EQ(quadSw.mergeInstances[0], expectedTiles) << "合成するタイルの数が、クラスタの矩形が触れるタイルの数と違う";
		EXPECT_EQ(quadMismatch, 0u) << "タイルの印が三角形の矩形を覆っていない(合成されない画素がある)";
	}

	/**
	* **順序なしのスロット確保**(MeshletCullViewParams::unorderedSlots。Docs/Design/MeshletUnorderedSlotAlloc.md)が、決定的なスキャン +
	* 二分探索と**集合として**同じカリング結果を出す: 生存数・予約総数・HW 担当の数・起動引数が一致し、[HW][SW] の各区画の
	* {インスタンス, クラスタ} が並べ替えると一致する。単一ビュー(AddPasses)とマルチビュー(順序なし + 順序ありの混在)の両方。
	* インスタンスは 150 個(wave をまたぐ)・視錐台の外のものを含む・HW と SW が混ざるしきい値。
	*/
	TEST_F(MeshletVisBufferTest, UnorderedSlotsMatchOrderedCullAsSets)
	{
		RenderMeshData meshData{ MakeBumpyGrid(16) };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"UnorderedSlotsGrid");
		_uploads->Flush();
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < 150; ++i)
		{
			// 15 × 10 の格子。x >= 9 の列は視錐台(±8)の外。大きさを変えて HW / SW 担当を混ぜる。
			const float x{ static_cast<float>(i % 15) * 1.3f - 8.5f };
			const float y{ static_cast<float>(i / 15) * 1.5f - 7.0f };
			const float scale{ 0.15f + 0.05f * static_cast<float>(i % 4) };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ scale, scale, scale }, Quaternion::Identity, Vector3f{ x, y, 0.0f })));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		const Vector3f forward{ 0.0f, 0.0f, 1.0f };
		const Vector3f right{ Vector3f::Cross(forward, Vector3f{ 0.0f, 1.0f, 0.0f }).NormalizedUnsafe() };
		const Vector3f up{ Vector3f::Cross(right, forward) };
		const Matrix44f viewProj{ MakeOrthoStandardZ(8.0f, 20.0f)
			* MakeLightView(right, up, Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -10.0f }) };
		const auto makeView = [&](const bool unordered)
		{
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(viewProj, v.frustumPlanes);
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = 256.0f / 16.0f;
			v.lodPixelThreshold = 0.0f; // LOD0 = インスタンスごとに多数のクラスタ(予約の先頭のずれを検出する)
			v.swPixelThreshold = 3.0f;
			v.swClustersPerGroup = kShadowSwClustersPerGroup;
			v.unorderedSlots = unordered;
			return v;
		};

		struct CullResult
		{
			uint32_t counters[8]{};
			uint32_t hwArgs[3]{};
			uint32_t swArgs[3]{};
			std::vector<uint64_t> hw{};
			std::vector<uint64_t> sw{};
			std::vector<uint64_t> raw{}; // 並べ替える前の密リスト(順序ありの決定性の比較用)
		};
		// [list(capacity×8) | counters 32 | hwArgs 16 | swArgs 16] をビューごとに読み、区画ごとに並べ替える。
		const auto readResults = [&](const bool multi, const MeshletCullViewParams* views, const uint32_t viewCount)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullOutputs outs[2]{};
			if (multi)
			{
				cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ views, viewCount }, outs);
			}
			else
			{
				for (uint32_t v = 0; v < viewCount; ++v)
				{
					outs[v] = cull.AddPasses(graph, scene, views[v]);
				}
			}
			const uint64_t listBytes{ uint64_t{ capacity } * 8 };
			const uint64_t blockBytes{ listBytes + 64 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = blockBytes * viewCount,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"UnorderedSlotsReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"UnorderedSlotsReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = blockBytes * viewCount, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess list[2]{};
				RGBufferReadAccess counters[2]{};
				RGBufferReadAccess hw[2]{};
				RGBufferReadAccess sw[2]{};
			};
			graph.AddComputePass<CopyData>(u8"UnorderedSlotsCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					for (uint32_t v = 0; v < viewCount; ++v)
					{
						data.list[v] = builder.Read(outs[v].visibleList, rhi::PipelineAccess::CopySrc);
						data.counters[v] = builder.Read(outs[v].counters, rhi::PipelineAccess::CopySrc);
						data.hw[v] = builder.Read(outs[v].hwDispatchArgs, rhi::PipelineAccess::CopySrc);
						data.sw[v] = builder.Read(outs[v].swDispatchArgs, rhi::PipelineAccess::CopySrc);
					}
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes, blockBytes, viewCount](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					for (uint32_t v = 0; v < viewCount; ++v)
					{
						const uint64_t base{ blockBytes * v };
						ctx.CopyBuffer(readback, base, registry.GetBuffer(data.list[v]), 0, listBytes);
						ctx.CopyBuffer(readback, base + listBytes, registry.GetBuffer(data.counters[v]), 0, 32);
						ctx.CopyBuffer(readback, base + listBytes + 32, registry.GetBuffer(data.hw[v]), 0, 16);
						ctx.CopyBuffer(readback, base + listBytes + 48, registry.GetBuffer(data.sw[v]), 0, 16);
					}
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			std::vector<CullResult> results(viewCount);
			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t v = 0; v < viewCount; ++v)
			{
				CullResult& r{ results[v] };
				const uint8_t* block{ bytes + blockBytes * v };
				std::memcpy(r.counters, block + listBytes, 32);
				std::memcpy(r.hwArgs, block + listBytes + 32, 12);
				std::memcpy(r.swArgs, block + listBytes + 48, 12);
				const auto* list{ reinterpret_cast<const uint32_t*>(block) };
				const uint32_t live{ (std::min)(r.counters[2], capacity) };
				const uint32_t hwCount{ (std::min)(r.counters[4], live) };
				for (uint32_t i = 0; i < live; ++i)
				{
					const uint64_t entry{ (uint64_t{ list[i * 2] } << 32) | list[i * 2 + 1] };
					(i < hwCount ? r.hw : r.sw).push_back(entry);
					r.raw.push_back(entry);
				}
				std::sort(r.hw.begin(), r.hw.end());
				std::sort(r.sw.begin(), r.sw.end());
			}
			_device->DestroyBuffer(readback);
			return results;
		};
		const auto expectSame = [](const CullResult& ordered, const CullResult& unordered, const char* const label)
		{
			SCOPED_TRACE(label);
			EXPECT_EQ(unordered.counters[0], ordered.counters[0]) << "可視インスタンス数";
			EXPECT_EQ(unordered.counters[1], ordered.counters[1]) << "予約総数";
			EXPECT_EQ(unordered.counters[2], ordered.counters[2]) << "生存数";
			EXPECT_EQ(unordered.counters[4], ordered.counters[4]) << "HW 担当の数";
			EXPECT_EQ(0, std::memcmp(unordered.hwArgs, ordered.hwArgs, 12)) << "HW の起動引数";
			EXPECT_EQ(0, std::memcmp(unordered.swArgs, ordered.swArgs, 12)) << "SW の起動引数";
			EXPECT_TRUE(unordered.hw == ordered.hw) << "HW 区画の {インスタンス, クラスタ} の集合";
			EXPECT_TRUE(unordered.sw == ordered.sw) << "SW 区画の {インスタンス, クラスタ} の集合";
		};

		const MeshletCullViewParams orderedView{ makeView(false) };
		const MeshletCullViewParams unorderedView{ makeView(true) };
		const std::vector<CullResult> ordered{ readResults(false, &orderedView, 1) };
		const std::vector<CullResult> unordered{ readResults(false, &unorderedView, 1) };
		std::printf("[unorderedslots] 可視インスタンス %u / 予約 %u / 生存 %u(HW %u)\n", ordered[0].counters[0], ordered[0].counters[1],
			ordered[0].counters[2], ordered[0].counters[4]);
		ASSERT_GT(ordered[0].counters[0], 64u) << "前提: 可視インスタンスが 1 wave を超える";
		ASSERT_LT(ordered[0].counters[0], 150u) << "前提: 視錐台の外のインスタンスがある";
		ASSERT_GT(ordered[0].counters[4], 0u) << "前提: HW 担当がある";
		ASSERT_GT(ordered[0].counters[2], ordered[0].counters[4]) << "前提: SW 担当がある";
		expectSame(ordered[0], unordered[0], "単一ビュー");

		const MeshletCullViewParams mixed[2]{ unorderedView, orderedView };
		const std::vector<CullResult> multi{ readResults(true, mixed, 2) };
		expectSame(ordered[0], multi[0], "マルチビュー(順序なし)");
		expectSame(ordered[0], multi[1], "マルチビュー(順序あり)");
		// 順序ありのビューは並べ替える前の並びも単独と同じ(主ビューの深度タイの決定性。順序なしのビューと混ぜても崩れない)。
		EXPECT_TRUE(multi[1].raw == ordered[0].raw) << "順序ありのビューの密リストの並びが変わった";
		EXPECT_FALSE(MeshletCullViewParams{}.unorderedSlots) << "既定(主ビュー)は順序あり";

		// 影マップ: 影の中で重なる 100 インスタンス(複数 wave)を順序あり / なしで描き、深度がビット一致(HW / SW)。
		{
			const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
			MeshFeature overlapMeshes{ *_device };
			std::vector<MeshHandle> overlap{};
			for (uint32_t i = 0; i < 100; ++i)
			{
				const float x{ static_cast<float>(i % 10) * 0.3f - 1.4f };
				const float y{ static_cast<float>(i / 10) * 0.3f - 1.4f };
				const float z{ 0.1f * static_cast<float>((i * 7) % 5) };
				overlap.push_back(overlapMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 0.6f, 0.6f, 0.6f }, Quaternion::Identity, Vector3f{ x, y, z })));
			}
			MeshletScene overlapScene{ *_device };
			overlapScene.Update(overlapMeshes);
			const auto unorderedEdit = [](MeshletCullViewParams& view) { view.unorderedSlots = true; };
			for (const bool swRaster : { false, true })
			{
				SCOPED_TRACE(swRaster ? "SW" : "HW");
				const std::vector<float> orderedDepth{ harness.RenderDepth(overlapScene, MeshletShadowMaterialInputs{}, swRaster,
					nullptr, true, nullptr, 4.0f) };
				const std::vector<float> unorderedDepth{ harness.RenderDepth(overlapScene, MeshletShadowMaterialInputs{}, swRaster,
					nullptr, true, nullptr, 4.0f, kShadowSwClustersPerGroup, unorderedEdit) };
				uint32_t covered{ 0 };
				for (const float d : orderedDepth)
				{
					covered += d < 1.0f ? 1u : 0u;
				}
				ASSERT_GT(covered, 1000u) << "前提: 影がある";
				EXPECT_EQ(0, std::memcmp(orderedDepth.data(), unorderedDepth.data(), orderedDepth.size() * sizeof(float)))
					<< "順序なしで影マップの深度が変わった";
			}
			for (const MeshHandle handle : overlap)
			{
				overlapMeshes.ReleaseMesh(handle);
			}
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
	}

	/**
	* 階層カリングの木(Docs/Design/MeshletHierarchyCull.md §2.1)は、非ページ化メッシュではメッシュレットの GPU バッファの末尾
	* (ストリーミングヘッダの後)に連結され、リソースの位置(メッシュレット SRV からの相対)を読むと cook の木と一致する。
	*/
	TEST_F(MeshletVisBufferTest, HierarchyIsAppendedToTheMeshletBuffer)
	{
		RenderMeshData meshData{ MakeBumpyGrid(64) };
		BuildMeshlets(meshData);
		ASSERT_FALSE(meshData.meshletHierarchy.empty()) << "前提: DAG を持つメッシュは木を持つ";
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData.View(), u8"HierarchyFlat");
		_uploads->Flush();
		const uint32_t offset{ _resource.MeshletHierarchyOffsetBytes() };
		ASSERT_NE(offset, 0u) << "木の位置がリソースに載っていない";
		ASSERT_EQ(meshData.meshletBoxes.size(), meshData.meshlets.size()) << "前提: クラスタの遮蔽の箱を持つ";
		EXPECT_EQ(offset, _resource.MeshletCullInfoOffsetBytes() + meshData.meshletCullInfo.size() * sizeof(MeshletCullInfo) + 16u
			+ meshData.meshletBoxes.size() * sizeof(MeshletOcclusionBox))
			<< "木はストリーミングヘッダとクラスタの遮蔽の箱(RenderPipeline.md §2-1-h)の直後";
		const uint64_t bytes{ meshData.meshletHierarchy.size() * sizeof(uint32_t) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = bytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HierarchyFlatReadback" }) };
		RenderGraph graph{ *_device, *_pool };
		const RGBufferHandle source{ graph.ImportBuffer(u8"HierarchyFlatMeshlets", _resource.MeshletBuffer(),
			_device->GetBufferDesc(_resource.MeshletBuffer()), rhi::PipelineAccess::SrvNonPixel, rhi::PipelineAccess::SrvNonPixel) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HierarchyFlatReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { RGBufferReadAccess source{}; };
		graph.AddComputePass<CopyData>(u8"HierarchyFlatCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.source = builder.Read(source, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, offset, bytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.source), offset, bytes);
			});
		graph.Compile();
		_device->WaitCpu(graph.Execute());
		EXPECT_EQ(0, std::memcmp(_device->GetMappedAddress(readback), meshData.meshletHierarchy.data(), bytes))
			<< "メッシュレットのバッファの木が cook の木と違う";
		_device->DestroyBuffer(readback);
	}

	/**
	* **階層カリング**(MeshletCullViewParams::hierarchyCull。Docs/Design/MeshletHierarchyCull.md)が従来の判定と同じ結果を出す:
	* 0(従来)/ 2(木の経路・枝を捨てない)/ 1(枝を捨てる)で、順序ありの単一ビューは密リストの並びまでバイト一致、マルチビュー
	* (順序なし + 順序ありの混在)は集合で一致し、生存数・予約総数・HW 担当の数・起動引数も一致する。モード 1 は木の経路を確かに通り
	* (仕事の数 > 0)、枝を実際に捨てる(仕事の数 < 予約数)。影マップの深度もビット一致(HW / SW)。
	*/
	TEST_F(MeshletVisBufferTest, HierarchyCullMatchesFlatCull)
	{
		RenderMeshData meshData{ MakeBumpyGrid(32) };
		BuildMeshlets(meshData);
		ASSERT_FALSE(meshData.meshletHierarchy.empty()) << "前提: 木を持つ";
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"HierarchyCullGrid");
		_uploads->Flush();
		ASSERT_NE(_resource.MeshletHierarchyOffsetBytes(), 0u);
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (uint32_t i = 0; i < 120; ++i)
		{
			// 大きさを変える = 投影の誤差が変わり、切り口の段がインスタンスごとに違う(枝を捨てる場面と捨てない場面)。
			const float x{ static_cast<float>(i % 12) * 1.3f - 7.5f };
			const float y{ static_cast<float>(i / 12) * 1.5f - 7.0f };
			const float scale{ 0.2f + 0.15f * static_cast<float>(i % 5) };
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ scale, scale, scale }, Quaternion::Identity, Vector3f{ x, y, 0.0f })));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		const Vector3f forward{ 0.0f, 0.0f, 1.0f };
		const Vector3f right{ Vector3f::Cross(forward, Vector3f{ 0.0f, 1.0f, 0.0f }).NormalizedUnsafe() };
		const Vector3f up{ Vector3f::Cross(right, forward) };
		const Matrix44f viewProj{ MakeOrthoStandardZ(8.0f, 20.0f)
			* MakeLightView(right, up, Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 0.0f, -10.0f }) };
		const auto makeView = [&](const uint32_t hierarchyCull, const bool unordered)
		{
			MeshletCullViewParams v{};
			BuildMeshletShadowFrustumPlanes(viewProj, v.frustumPlanes);
			v.orthoLod = true;
			v.coneCullEnabled = false;
			v.lodScale = 512.0f / 16.0f;
			v.lodPixelThreshold = 1.0f;
			v.swPixelThreshold = 24.0f;
			v.swClustersPerGroup = kShadowSwClustersPerGroup;
			v.unorderedSlots = unordered;
			v.hierarchyCull = hierarchyCull;
			return v;
		};

		struct CullResult
		{
			uint32_t counters[8]{};
			uint32_t hwArgs[3]{};
			uint32_t swArgs[3]{};
			uint32_t hierarchy[64]{}; // 256 B(MeshletHierarchyCull.md §8.2。[24..39] = 段ごとの完了グループ数)
			std::vector<uint64_t> raw{};
			std::vector<uint64_t> sorted{};
		};
		const auto readResults = [&](const bool multi, const MeshletCullViewParams* views, const uint32_t viewCount)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullOutputs outs[2]{};
			if (multi)
			{
				cull.AddMultiViewPasses(graph, scene, Span<const MeshletCullViewParams>{ views, viewCount }, outs);
			}
			else
			{
				for (uint32_t v = 0; v < viewCount; ++v)
				{
					outs[v] = cull.AddPasses(graph, scene, views[v]);
				}
			}
			const uint64_t listBytes{ uint64_t{ capacity } * 8 };
			const uint64_t blockBytes{ listBytes + 64 + 256 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = blockBytes * viewCount,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HierarchyCullReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HierarchyCullReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = blockBytes * viewCount, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess list[2]{};
				RGBufferReadAccess counters[2]{};
				RGBufferReadAccess hw[2]{};
				RGBufferReadAccess sw[2]{};
				RGBufferReadAccess hierarchy[2]{};
			};
			graph.AddComputePass<CopyData>(u8"HierarchyCullCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					for (uint32_t v = 0; v < viewCount; ++v)
					{
						data.list[v] = builder.Read(outs[v].visibleList, rhi::PipelineAccess::CopySrc);
						data.counters[v] = builder.Read(outs[v].counters, rhi::PipelineAccess::CopySrc);
						if (outs[v].hwDispatchArgs.IsValid())
						{
							data.hw[v] = builder.Read(outs[v].hwDispatchArgs, rhi::PipelineAccess::CopySrc);
							data.sw[v] = builder.Read(outs[v].swDispatchArgs, rhi::PipelineAccess::CopySrc);
						}
						if (outs[v].hierarchyCounters.IsValid())
						{
							data.hierarchy[v] = builder.Read(outs[v].hierarchyCounters, rhi::PipelineAccess::CopySrc);
						}
					}
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes, blockBytes, viewCount](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					for (uint32_t v = 0; v < viewCount; ++v)
					{
						const uint64_t base{ blockBytes * v };
						ctx.CopyBuffer(readback, base, registry.GetBuffer(data.list[v]), 0, listBytes);
						ctx.CopyBuffer(readback, base + listBytes, registry.GetBuffer(data.counters[v]), 0, 32);
						if (data.hw[v].IsValid())
						{
							ctx.CopyBuffer(readback, base + listBytes + 32, registry.GetBuffer(data.hw[v]), 0, 16);
							ctx.CopyBuffer(readback, base + listBytes + 48, registry.GetBuffer(data.sw[v]), 0, 16);
						}
						if (data.hierarchy[v].IsValid())
						{
							ctx.CopyBuffer(readback, base + listBytes + 64, registry.GetBuffer(data.hierarchy[v]), 0, 256);
						}
					}
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			std::vector<CullResult> results(viewCount);
			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t v = 0; v < viewCount; ++v)
			{
				CullResult& r{ results[v] };
				const uint8_t* block{ bytes + blockBytes * v };
				std::memcpy(r.counters, block + listBytes, 32);
				if (outs[v].hwDispatchArgs.IsValid()) // ハイブリッドで無いビュー(透視のケース)は起動引数が無い = 0 のまま比べる
				{
					std::memcpy(r.hwArgs, block + listBytes + 32, 12);
					std::memcpy(r.swArgs, block + listBytes + 48, 12);
				}
				if (outs[v].hierarchyCounters.IsValid())
				{
					std::memcpy(r.hierarchy, block + listBytes + 64, 256);
				}
				const auto* list{ reinterpret_cast<const uint32_t*>(block) };
				const uint32_t live{ (std::min)(r.counters[2], capacity) };
				for (uint32_t i = 0; i < live; ++i)
				{
					r.raw.push_back((uint64_t{ list[i * 2] } << 32) | list[i * 2 + 1]);
				}
				r.sorted = r.raw;
				std::sort(r.sorted.begin(), r.sorted.end());
			}
			_device->DestroyBuffer(readback);
			return results;
		};
		const auto expectSame = [](const CullResult& expected, const CullResult& actual, const bool ordered, const char* const label)
		{
			SCOPED_TRACE(label);
			EXPECT_EQ(actual.counters[0], expected.counters[0]) << "可視インスタンス数";
			EXPECT_EQ(actual.counters[1], expected.counters[1]) << "予約総数";
			EXPECT_EQ(actual.counters[2], expected.counters[2]) << "生存数";
			EXPECT_EQ(actual.counters[4], expected.counters[4]) << "HW 担当の数";
			EXPECT_EQ(0, std::memcmp(actual.hwArgs, expected.hwArgs, 12)) << "HW の起動引数";
			EXPECT_EQ(0, std::memcmp(actual.swArgs, expected.swArgs, 12)) << "SW の起動引数";
			if (ordered)
			{
				EXPECT_TRUE(actual.raw == expected.raw) << "密リストの並び";
			}
			EXPECT_TRUE(actual.sorted == expected.sorted) << "{インスタンス, クラスタ} の集合";
		};

		// 単一ビュー・順序あり(主ビューと同じ決定的なスロット): 0 / 2 / 1 で並びまで一致。
		const MeshletCullViewParams flat{ makeView(0, false) };
		const MeshletCullViewParams noPrune{ makeView(2, false) };
		const MeshletCullViewParams prune{ makeView(1, false) };
		const CullResult base{ readResults(false, &flat, 1)[0] };
		const CullResult all{ readResults(false, &noPrune, 1)[0] };
		const CullResult pruned{ readResults(false, &prune, 1)[0] };
		std::printf("[hierarchycull] 可視インスタンス %u / 予約 %u / 生存 %u(HW %u)/ 木: 葉 %u→%u・仕事 %u→%u\n",
			base.counters[0], base.counters[1], base.counters[2], base.counters[4], all.hierarchy[0], pruned.hierarchy[0],
			all.hierarchy[1], pruned.hierarchy[1]);
		ASSERT_GT(base.counters[2], 0u) << "前提: 生存クラスタがある";
		ASSERT_GT(base.counters[4], 0u) << "前提: HW 担当がある";
		ASSERT_GT(base.counters[2], base.counters[4]) << "前提: SW 担当がある";
		EXPECT_EQ(all.hierarchy[1], base.counters[1]) << "枝を捨てない木の経路は予約した全スロットを判定する";
		EXPECT_GT(pruned.hierarchy[1], 0u) << "木の経路を通っていない";
		EXPECT_LT(pruned.hierarchy[1], base.counters[1]) << "枝が捨てられていない(仕事の数 = 予約数)";
		expectSame(base, all, true, "単一ビュー・枝を捨てない");
		expectSame(base, pruned, true, "単一ビュー・枝を捨てる");
		const MeshletCullViewParams prunedUnordered{ makeView(1, true) };
		expectSame(base, readResults(false, &prunedUnordered, 1)[0], false, "単一ビュー・順序なし + 木");

		// 全部が見えないビュー(視錐台が全部を落とす = 段の一覧が空): 空の段でも連鎖が途切れず(次の段と判定の引数が書かれ)、生存 0 で一致。
		{
			MeshletCullViewParams nothing{ makeView(1, false) };
			for (float* plane : { nothing.frustumPlanes[0], nothing.frustumPlanes[1] })
			{
				plane[0] = 0.0f; plane[1] = 0.0f; plane[2] = 0.0f; plane[3] = -1.0e30f; // dot + w < -r を常に満たす = 全部外
			}
			const CullResult emptyTree{ readResults(false, &nothing, 1)[0] };
			nothing.hierarchyCull = 0;
			const CullResult emptyFlat{ readResults(false, &nothing, 1)[0] };
			EXPECT_EQ(emptyTree.counters[0], 0u) << "前提: 可視インスタンスが無い";
			EXPECT_EQ(emptyTree.hierarchy[1], 0u) << "仕事が無い";
			expectSame(emptyFlat, emptyTree, true, "全部が見えないビュー(空の段の連鎖)");
			// 連鎖が途切れていないこと: 予定した全部の段(1..木の深さ)が「空でも 1 グループ」完了している(段ごとの完了数 = byte 96 + 4 × 段)。
			const uint32_t depth{ _resource.MeshletHierarchyDepth() };
			ASSERT_GE(depth, 1u) << "前提: 木に内部ノードがある";
			for (uint32_t level = 1; level <= depth; ++level)
			{
				EXPECT_EQ(emptyTree.hierarchy[24 + level], 1u) << "段 " << level << " が起動していない(空の段で連鎖が途切れた)";
			}
			EXPECT_EQ(emptyTree.hierarchy[24 + depth + 1], 0u) << "予定の外の段が起動した";
			// 空のフレームの後の普通のフレーム(プールの再利用で前の引数が残らない)。
			expectSame(base, readResults(false, &prune, 1)[0], true, "空のフレームの後");
		}

		// マルチビュー: 順序なし + 木 / 順序あり + 木(従来の単一ビューの結果と比べる)。
		const MeshletCullViewParams mixed[2]{ makeView(1, true), makeView(1, false) };
		const std::vector<CullResult> multi{ readResults(true, mixed, 2) };
		expectSame(base, multi[0], false, "マルチビュー・順序なし + 木");
		expectSame(base, multi[1], true, "マルチビュー・順序あり + 木");
		EXPECT_LT(multi[0].hierarchy[1], base.counters[1]);

		// 透視投影(主ビューと同じ距離で割る誤差): 近いカメラで距離がインスタンスごとに大きく違う = ノードの球の半径が枝を捨てる
		// 境界に効く。0 / 2 / 1 で並びまで一致し、枝が捨てられる。
		{
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -4.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.5707963f, 1.0f, 0.1f) };
			const Matrix44f perspectiveViewProj{ viewToClip * worldToView };
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));
			const auto makePerspective = [&](const uint32_t hierarchyCull)
			{
				MeshletCullViewParams v{};
				BuildMeshletFrustumPlanes(perspectiveViewProj, v.frustumPlanes);
				v.cameraPos = Vector3f{ 0.0f, 0.0f, -4.0f };
				v.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
				v.lodScale = 0.5f * 512.0f * m[5];
				v.lodPixelThreshold = 1.0f;
				v.hierarchyCull = hierarchyCull;
				return v;
			};
			const MeshletCullViewParams pFlat{ makePerspective(0) };
			const MeshletCullViewParams pAll{ makePerspective(2) };
			const MeshletCullViewParams pPrune{ makePerspective(1) };
			const CullResult perspectiveBase{ readResults(false, &pFlat, 1)[0] };
			const CullResult perspectiveAll{ readResults(false, &pAll, 1)[0] };
			const CullResult perspectivePruned{ readResults(false, &pPrune, 1)[0] };
			std::printf("[hierarchycull] 透視: 予約 %u / 生存 %u / 仕事 %u→%u\n", perspectiveBase.counters[1], perspectiveBase.counters[2],
				perspectiveAll.hierarchy[1], perspectivePruned.hierarchy[1]);
			ASSERT_GT(perspectiveBase.counters[2], 0u) << "前提: 生存クラスタがある";
			EXPECT_GT(perspectivePruned.hierarchy[1], 0u);
			EXPECT_LT(perspectivePruned.hierarchy[1], perspectiveBase.counters[1]) << "透視で枝が捨てられていない";
			expectSame(perspectiveBase, perspectiveAll, true, "透視・枝を捨てない");
			expectSame(perspectiveBase, perspectivePruned, true, "透視・枝を捨てる");
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}

		// 影マップ: 木の経路(順序なし + 枝を捨てる)で HW / SW の深度がビット一致。
		{
			const MeshletShadowMaskedHarness harness{ *_device, *_pool, *_shaders, *_psoCache };
			MeshFeature shadowMeshes{ *_device };
			std::vector<MeshHandle> shadowHandles{};
			for (uint32_t i = 0; i < 80; ++i)
			{
				const float x{ static_cast<float>(i % 10) * 0.35f - 1.6f };
				const float y{ static_cast<float>(i / 10) * 0.35f - 1.4f };
				const float scale{ 0.05f + 0.03f * static_cast<float>(i % 4) };
				shadowHandles.push_back(shadowMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ scale, scale, scale }, Quaternion::Identity, Vector3f{ x, y, 0.1f * static_cast<float>(i % 3) })));
			}
			MeshletScene shadowScene{ *_device };
			shadowScene.Update(shadowMeshes);
			const auto hierarchyEdit = [](MeshletCullViewParams& view) { view.unorderedSlots = true; view.hierarchyCull = 1; view.lodPixelThreshold = 1.0f; };
			const auto flatEdit = [](MeshletCullViewParams& view) { view.hierarchyCull = 0; view.lodPixelThreshold = 1.0f; }; // 従来の経路が基準
			for (const bool swRaster : { false, true })
			{
				SCOPED_TRACE(swRaster ? "SW" : "HW");
				const std::vector<float> flatDepth{ harness.RenderDepth(shadowScene, MeshletShadowMaterialInputs{}, swRaster,
					nullptr, true, nullptr, 4.0f, kShadowSwClustersPerGroup, flatEdit) };
				const std::vector<float> hierarchyDepth{ harness.RenderDepth(shadowScene, MeshletShadowMaterialInputs{}, swRaster,
					nullptr, true, nullptr, 4.0f, kShadowSwClustersPerGroup, hierarchyEdit) };
				uint32_t covered{ 0 };
				for (const float d : flatDepth)
				{
					covered += d < 1.0f ? 1u : 0u;
				}
				ASSERT_GT(covered, 500u) << "前提: 影がある";
				EXPECT_EQ(0, std::memcmp(flatDepth.data(), hierarchyDepth.data(), flatDepth.size() * sizeof(float)))
					<< "木の経路で影マップの深度が変わった";
			}
			for (const MeshHandle handle : shadowHandles)
			{
				shadowMeshes.ReleaseMesh(handle);
			}
		}
	}

	/**
	* 階層カリングの経路の相 1 の退避(二相)が従来と同じ集合になる(Docs/Design/MeshletHierarchyCull.md §8.2)。木の経路の退避は密の一覧
	* (件数 = hierarchyCounters[byte12])、従来は疎(スロット = index)なので {インスタンス, クラスタ} の集合で比べる。
	* A(従来・LOD0)で多くのスロットに退避エントリを書いてから(プールの再利用で古い中身が残る状況)、B(木・LOD 誤差 1)と
	* C(従来・LOD 誤差 1 = 正解)を比べる。
	*/
	TEST_F(MeshletVisBufferTest, HierarchyCullDeferredListMatchesFlatCull)
	{
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"HierarchyDeferredOccluder");
		RenderMeshData gridData{ MakeBumpyGrid(32) };
		BuildMeshlets(gridData);
		StaticMeshRenderResource gridResource{ StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"HierarchyDeferredGrid") };
		_uploads->Flush();
		ASSERT_NE(gridResource.MeshletHierarchyOffsetBytes(), 0u) << "前提: 格子は木を持つ";

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));

		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> grids{};
		for (uint32_t i = 0; i < 4; ++i)
		{
			grids.push_back(meshes.AcquireMesh(gridResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.5f, 0.5f, 0.5f }, Quaternion::Identity, Vector3f{ -1.0f + 2.0f * static_cast<float>(i % 2), -1.0f + 2.0f * static_cast<float>(i / 2), 4.0f + static_cast<float>(i) })));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };

		struct Phase1
		{
			uint32_t reserved{ 0 };
			uint32_t work{ 0 };
			std::vector<uint64_t> deferred{}; // {インスタンス, クラスタ}(整列)
			std::vector<uint32_t> sparse{};   // 従来の経路だけ: 疎の退避リストの生の値(予約の範囲)
		};
		const auto runPhase1 = [&](const uint32_t hierarchyCull, const float lodPixelThreshold)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullViewParams occView{};
			BuildMeshletFrustumPlanes(viewProj, occView.frustumPlanes);
			occView.cameraPos = CameraPositionFromWorldToView(worldToView);
			occView.viewForward = CameraForwardFromWorldToView(worldToView);
			occView.lodScale = 0.5f * 64.0f * m[5];
			const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, occView) };
			const VisBufferOutput occVis{ visBuffer.AddPass(graph, 64, 64, occScene, occCull, viewProj) };
			const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, 64, 64) };

			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			v.lodScale = 0.5f * 64.0f * m[5];
			v.lodPixelThreshold = lodPixelThreshold;
			v.prevViewProj = viewProj;
			v.hzb = prevHzb.texture;
			v.hzbWidth = HzbPass::HalfDimension(64);
			v.hzbHeight = HzbPass::HalfDimension(64);
			v.hzbMipCount = prevHzb.mipLevels;
			v.occlusionEnabled = true;
			v.occlusionMinHzbTexels = 4;
			v.twoPhaseDeferred = true;
			v.hierarchyCull = hierarchyCull;
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, v) };
			const uint64_t listBytes{ uint64_t{ capacity } * 8 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = listBytes + 48,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HierarchyDeferredReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HierarchyDeferredReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = listBytes + 48, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess deferred{}; RGBufferReadAccess counters{}; RGBufferReadAccess hierarchy{}; };
			graph.AddComputePass<CopyData>(u8"HierarchyDeferredCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.deferred = builder.Read(cull1.deferredList, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
					if (cull1.hierarchyCounters.IsValid())
					{
						data.hierarchy = builder.Read(cull1.hierarchyCounters, rhi::PipelineAccess::CopySrc);
					}
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.deferred), 0, listBytes);
					ctx.CopyBuffer(readback, listBytes, registry.GetBuffer(data.counters), 0, 32);
					if (data.hierarchy.IsValid())
					{
						ctx.CopyBuffer(readback, listBytes + 32, registry.GetBuffer(data.hierarchy), 0, 16);
					}
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			Phase1 result{};
			const auto* words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
			result.reserved = (std::min)(words[capacity * 2 + 1], capacity);
			result.work = words[capacity * 2 + 8 + 1];
			constexpr uint64_t kEmptyMeshletIndex{ 0xFFFFFFFFu }; // 疎の退避リストの空きの印(meshletIndex 側)
			if (cull1.deferredListIsCompact)
			{
				// 木の経路: 密の一覧(件数 = hierarchyCounters[byte12] = words[.. + 8 + 3])。
				const uint32_t count{ (std::min)(words[capacity * 2 + 8 + 3], capacity) };
				for (uint32_t i = 0; i < count; ++i)
				{
					result.deferred.push_back((uint64_t{ words[i * 2] } << 32) | words[i * 2 + 1]);
				}
			}
			else
			{
				result.sparse.assign(words, words + static_cast<size_t>(result.reserved) * 2);
				for (uint32_t i = 0; i < result.reserved; ++i)
				{
					if (words[i * 2 + 1] != kEmptyMeshletIndex)
					{
						result.deferred.push_back((uint64_t{ words[i * 2] } << 32) | words[i * 2 + 1]);
					}
				}
			}
			std::sort(result.deferred.begin(), result.deferred.end());
			_device->DestroyBuffer(readback);
			return result;
		};
		constexpr uint32_t kEmptyMeshletIndex{ 0xFFFFFFFFu };
		const Phase1 a{ runPhase1(0, 0.0f) };
		const Phase1 b{ runPhase1(1, 1.0f) };
		const Phase1 c{ runPhase1(0, 1.0f) };
		uint32_t staleCandidates{ 0 };
		for (uint32_t i = 0; i < c.reserved && i < a.reserved; ++i)
		{
			const bool aEntry{ a.sparse[i * 2 + 1] != kEmptyMeshletIndex };
			const bool cEntry{ c.sparse[i * 2 + 1] != kEmptyMeshletIndex };
			staleCandidates += (aEntry && !cEntry) ? 1u : 0u;
		}
		std::printf("[hierarchydeferred] 予約 %u / 木の仕事 %u / 退避 C %zu / A にあって C に無い %u\n", c.reserved, b.work, c.deferred.size(), staleCandidates);
		ASSERT_EQ(b.reserved, c.reserved);
		ASSERT_FALSE(c.deferred.empty()) << "前提: 退避されるクラスタがある";
		ASSERT_GT(staleCandidates, 0u) << "前提: A が C に無い退避エントリを書いた(古い中身が残りうる)";
		ASSERT_LT(b.work, b.reserved) << "前提: 木が判定しないスロットがある";
		EXPECT_TRUE(b.deferred == c.deferred) << "木の経路の退避の集合が従来と違う";

		for (const MeshHandle grid : grids)
		{
			meshes.ReleaseMesh(grid);
		}
		occMeshes.ReleaseMesh(occ);
		_device->WaitIdle();
		gridResource.Destroy(*_device);
	}

	/**
	* 木の経路の相 1 の数の恒等式(MeshletCookQuality.md §86): 判定したクラスタ(Candidates = hierCounters[byte4])= 落ちた理由の和
	* (byte 196..223 = 視錐台 / LOD / 寄与 / 遮蔽 / 裏向き / 頂点の矩形 / 判定しなかった)+ 相 1 の生存(byte 8)。生存は詰めた後の
	* 描くクラスタの数(カリングの counters[byte8])とも一致する(同じスロットを 2 回生存に積まない)。stats.Meshlet の
	* [MeshletStatsReasons] の行はこのカウンタの写し。視錐台・LOD・遮蔽が実際に出る場面で、頂点の矩形(VertexRefine)の有無・
	* ノードの遮蔽の有無の 4 通りで確かめる。
	*/
	TEST_F(MeshletVisBufferTest, HierarchyCullCandidatesEqualReasonsPlusSurvivors)
	{
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"CandidatesIdentityOccluder");
		RenderMeshData gridData{ MakeBumpyGrid(96) };
		BuildMeshlets(gridData);
		StaticMeshRenderResource gridResource{ StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"CandidatesIdentityGrid") };
		_uploads->Flush();
		ASSERT_NE(gridResource.MeshletHierarchyOffsetBytes(), 0u) << "前提: 格子は木を持つ";

		constexpr uint32_t kSize{ 256 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));

		// 遮蔽物(画面の左半分を覆う板。z = 0.5)。格子: 板の奥(遮蔽)・右半分の奥(見える)・画面の右端をまたぐ(視錐台)・手前(見える)。
		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 10.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f{ -5.0f, 0.0f, 0.5f })) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> grids{};
		const auto addGrid = [&](const float scale, const Vector3f position, const float yaw)
		{
			grids.push_back(meshes.AcquireMesh(gridResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ scale, scale, scale }, Quaternion::FromRotationY(yaw), position)));
		};
		for (uint32_t i = 0; i < 4; ++i)
		{
			const float f{ static_cast<float>(i) };
			addGrid(0.6f, Vector3f{ -1.6f - 0.4f * f, -0.8f + 0.5f * f, 4.0f + f }, 0.3f * f);
			addGrid(0.6f, Vector3f{ 1.2f + 0.3f * f, -0.8f + 0.5f * f, 4.0f + f }, 0.5f + 0.3f * f);
		}
		addGrid(2.5f, Vector3f{ 3.4f, 0.0f, 4.0f }, 0.2f);   // 画面の右端をまたぐ
		addGrid(0.15f, Vector3f{ 0.3f, 0.1f, -1.0f }, 0.4f); // 手前(遮蔽物より前)
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		struct Counts
		{
			uint32_t hierarchy[64]{};
			uint32_t counters[8]{};
		};
		const auto runPhase1 = [&](const bool vertexRefine, const uint32_t nodeOcclusion)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			MeshletCullViewParams occView{};
			BuildMeshletFrustumPlanes(viewProj, occView.frustumPlanes);
			occView.cameraPos = CameraPositionFromWorldToView(worldToView);
			occView.viewForward = CameraForwardFromWorldToView(worldToView);
			occView.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
			const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, occView) };
			const VisBufferOutput occVis{ visBuffer.AddPass(graph, kSize, kSize, occScene, occCull, viewProj) };
			const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, kSize, kSize) };

			MeshletCullViewParams v{};
			BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
			v.cameraPos = CameraPositionFromWorldToView(worldToView);
			v.viewForward = CameraForwardFromWorldToView(worldToView);
			v.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
			v.lodPixelThreshold = 1.0f; // 既定の T(段の違うクラスタが LOD で落ちる)
			v.clusterLodEnabled = true;
			v.prevViewProj = viewProj;
			v.hzb = prevHzb.texture;
			v.hzbWidth = HzbPass::HalfDimension(kSize);
			v.hzbHeight = HzbPass::HalfDimension(kSize);
			v.hzbMipCount = prevHzb.mipLevels;
			v.occlusionEnabled = true;
			v.occlusionMinHzbTexels = 1;
			v.occlusionVertexRefine = vertexRefine;
			v.twoPhaseDeferred = true;
			v.hierarchyCull = 1;
			v.hierarchyNodeOcclusion = nodeOcclusion;
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, v) };
			EXPECT_TRUE(cull1.hierarchyCounters.IsValid()) << "木の経路を通っていない";
			constexpr uint64_t kBytes{ 256 + 32 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CandidatesIdentityReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CandidatesIdentityReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess counters{}; RGBufferReadAccess hierarchy{}; };
			graph.AddComputePass<CopyData>(u8"CandidatesIdentityCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
					data.hierarchy = builder.Read(cull1.hierarchyCounters, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.hierarchy), 0, 256);
					ctx.CopyBuffer(readback, 256, registry.GetBuffer(data.counters), 0, 32);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			Counts result{};
			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			std::memcpy(result.hierarchy, bytes, 256);
			std::memcpy(result.counters, bytes + 256, 32);
			_device->DestroyBuffer(readback);
			return result;
		};

		// hierCounters の語(MeshletCull.slang の kHierCounter*): [1] 仕事 = Candidates / [2] 相 1 の生存 /
		// [49..53] 視錐台・LOD・寄与・遮蔽・裏向き / [54] 頂点の矩形 / [55] 判定しなかった。カリングの counters[2] = 詰めた後の生存数。
		uint32_t refineTotal{ 0 };
		for (const bool vertexRefine : { false, true })
		{
			for (const uint32_t nodeOcclusion : { 0u, 1u })
			{
				SCOPED_TRACE(testing::Message() << "vertexRefine " << vertexRefine << " nodeOcclusion " << nodeOcclusion);
				const Counts c{ runPhase1(vertexRefine, nodeOcclusion) };
				const uint32_t* h{ c.hierarchy };
				uint32_t reasons{ 0 };
				for (uint32_t i = 49; i <= 55; ++i)
				{
					reasons += h[i];
				}
				std::printf("[candidates] refine %d node %u: Candidates %u = 視錐台 %u + LOD %u + 寄与 %u + 遮蔽 %u + 裏向き %u + 頂点の矩形 %u"
					" + 判定せず %u + 生存 %u(差 %d)/ 描く %u\n", vertexRefine ? 1 : 0, nodeOcclusion, h[1], h[49], h[50], h[51], h[52], h[53],
					h[54], h[55], h[2], static_cast<int32_t>(h[1]) - static_cast<int32_t>(reasons + h[2]), c.counters[2]);
				ASSERT_GT(h[49], 0u) << "前提: 視錐台で落ちるクラスタがある";
				ASSERT_GT(h[50], 0u) << "前提: LOD で落ちるクラスタがある";
				ASSERT_GT(h[52] + h[54], 0u) << "前提: 遮蔽で落ちるクラスタがある";
				ASSERT_GT(h[2], 0u) << "前提: 生存がある";
				EXPECT_EQ(h[1], reasons + h[2]) << "Candidates が落ちた理由の和 + 生存と一致しない";
				EXPECT_EQ(h[2], c.counters[2]) << "生存の一覧の件数が詰めた後の描くクラスタの数と違う";
				EXPECT_EQ(h[55], 0u) << "判定しなかった仕事がある(予約の外)";
				if (!vertexRefine)
				{
					EXPECT_EQ(h[54], 0u) << "VertexRefine を切っても頂点の矩形の理由が出る";
				}
				refineTotal += h[54];
			}
		}
		EXPECT_GT(refineTotal, 0u) << "前提: 頂点の矩形で隠れるクラスタがある(理由の行を外すと恒等式が崩れることを確かめる側)";

		for (const MeshHandle grid : grids)
		{
			meshes.ReleaseMesh(grid);
		}
		occMeshes.ReleaseMesh(occ);
		_device->WaitIdle();
		gridResource.Destroy(*_device);
	}

	/**
	* 二相 render-once の相 2 も木の経路(Docs/Design/MeshletHierarchyCull.md §8.2)で従来と同じ: 相 1 の密リスト [0, n1) と相 2 の追記
	* [n1, n1 + n2) が並びまで一致し、生存数 n1・復活数 n2・相 2 の起動引数も一致する。相 1 は前フレームの Hi-Z(遮蔽物)、相 2 は
	* 相 1 の深度の Hi-Z で再判定する(遮蔽物の無い面が復活する)。
	*/
	TEST_F(MeshletVisBufferTest, HierarchyTwoPhaseMatchesFlatCull)
	{
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"HierarchyTwoPhaseOccluder");
		RenderMeshData gridData{ MakeBumpyGrid(32) };
		BuildMeshlets(gridData);
		StaticMeshRenderResource gridResource{ StaticMeshRenderResource::Create(*_device, *_uploads, gridData, u8"HierarchyTwoPhaseGrid") };
		_uploads->Flush();
		ASSERT_NE(gridResource.MeshletHierarchyOffsetBytes(), 0u) << "前提: 格子は木を持つ";

		constexpr uint32_t kSize{ 64 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));

		// 遮蔽物(画面全体を覆う板。z = 0.5)。手前(z = −0.8)の小さな格子 1 つは相 1 で見え、奥(z ≥ 4)の格子 6 つは退避 →
		// 相 2 で(相 1 の深度 = 手前の格子だけの Hi-Z で。奥の格子は画面の別の場所)復活する。
		MeshFeature occMeshes{ *_device };
		const MeshHandle occ{ occMeshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero)) };
		MeshletScene occScene{ *_device };
		occScene.Update(occMeshes);
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> grids{};
		grids.push_back(meshes.AcquireMesh(gridResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 0.1f, 0.1f, 0.1f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -0.8f })));
		for (uint32_t i = 0; i < 6; ++i)
		{
			grids.push_back(meshes.AcquireMesh(gridResource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.4f, 0.4f, 0.4f }, Quaternion::Identity,
				Vector3f{ -2.4f + 4.8f * static_cast<float>(i % 2), -0.8f + 0.8f * static_cast<float>(i / 2), 4.0f + 0.5f * static_cast<float>(i) })));
		}
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		struct Result
		{
			uint32_t counters[8]{};
			uint32_t args2[3]{};
			uint32_t hierarchy[8]{};
			std::vector<uint64_t> list{}; // 密リスト [0, n1 + n2)(並びのまま)
		};
		const auto run = [&](const uint32_t hierarchyCull, const uint32_t nodeOcclusion)
		{
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			HzbPass hzbPass{ *_device, *_shaders, *_psoCache };
			HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const auto makeView = [&](const RGTextureHandle hzb, const uint32_t mips)
			{
				MeshletCullViewParams v{};
				BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
				v.cameraPos = CameraPositionFromWorldToView(worldToView);
				v.viewForward = CameraForwardFromWorldToView(worldToView);
				v.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
				v.lodPixelThreshold = 0.0f; // 最細のクラスタ(球が小さい = 半分を覆う遮蔽物に丸ごと隠れるクラスタができる)
				v.prevViewProj = viewProj;
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(kSize);
				v.hzbHeight = HzbPass::HalfDimension(kSize);
				v.hzbMipCount = mips;
				v.occlusionEnabled = hzb.IsValid();
				v.occlusionMinHzbTexels = 1;
				v.hierarchyCull = hierarchyCull;
				v.hierarchyNodeOcclusion = nodeOcclusion;
				return v;
			};
			// 遮蔽物の深度 → 前フレームの Hi-Z。
			const MeshletCullOutputs occCull{ cull.AddPasses(graph, occScene, makeView(RGTextureHandle{}, 0)) };
			const VisBufferOutput occVis{ visBuffer.AddPass(graph, kSize, kSize, occScene, occCull, viewProj) };
			const HzbResult prevHzb{ hzbPass.AddPass(graph, occVis.depth, kSize, kSize) };
			// 相 1(二相)→ 相 1 の深度の Hi-Z → 相 2。
			MeshletCullViewParams phase1View{ makeView(prevHzb.texture, prevHzb.mipLevels) };
			phase1View.twoPhaseDeferred = true;
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
			const VisBufferOutput vis1{ visBuffer.AddPass(graph, kSize, kSize, scene, cull1, viewProj) };
			const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, kSize, kSize) };
			const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1, makeView(hzb1.texture, hzb1.mipLevels)) };
			EXPECT_TRUE(deferredOut.meshDispatchArgs.IsValid());
			const uint64_t listBytes{ uint64_t{ capacity } * 8 };
			const uint64_t total{ listBytes + 32 + 16 + 32 };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = total,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HierarchyTwoPhaseReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HierarchyTwoPhaseReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = total, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; RGBufferReadAccess args2{}; RGBufferReadAccess hierarchy{}; };
			graph.AddComputePass<CopyData>(u8"HierarchyTwoPhaseCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.list = builder.Read(cull1.visibleList, rhi::PipelineAccess::CopySrc); // 相 2 の追記の後
					data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
					data.args2 = builder.Read(deferredOut.meshDispatchArgs, rhi::PipelineAccess::CopySrc);
					if (cull1.hierarchyCounters.IsValid())
					{
						data.hierarchy = builder.Read(cull1.hierarchyCounters, rhi::PipelineAccess::CopySrc);
					}
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, listBytes);
					ctx.CopyBuffer(readback, listBytes, registry.GetBuffer(data.counters), 0, 32);
					ctx.CopyBuffer(readback, listBytes + 32, registry.GetBuffer(data.args2), 0, 16);
					if (data.hierarchy.IsValid())
					{
						ctx.CopyBuffer(readback, listBytes + 48, registry.GetBuffer(data.hierarchy), 0, 32);
					}
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			Result r{};
			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			std::memcpy(r.counters, bytes + listBytes, 32);
			std::memcpy(r.args2, bytes + listBytes + 32, 12);
			if (cull1.hierarchyCounters.IsValid())
			{
				std::memcpy(r.hierarchy, bytes + listBytes + 48, 32);
			}
			const auto* list{ reinterpret_cast<const uint32_t*>(bytes) };
			const uint32_t n{ (std::min)(r.counters[2] + r.counters[3], capacity) };
			for (uint32_t i = 0; i < n; ++i)
			{
				r.list.push_back((uint64_t{ list[i * 2] } << 32) | list[i * 2 + 1]);
			}
			_device->DestroyBuffer(readback);
			return r;
		};
		const Result flat{ run(0, 0) };
		const Result tree{ run(1, 0) };
		// ノードの遮蔽(MeshletHierarchyCull.md §9): 奥の格子の根(= インスタンス)とノードは前フレームの Hi-Z(遮蔽物)に隠れて相 1 で退避され、
		// 相 2 で今フレームの Hi-Z で判定し直される。描く集合・密リストの並び・相 2 の起動引数は木の経路と同じ。
		const Result node{ run(1, 1) };
		std::printf("[hierarchytwophase] 予約 %u / 相 1 生存 %u / 復活 %u / 木: 仕事 %u・生存 %u・退避 %u・復活 %u\n",
			flat.counters[1], flat.counters[2], flat.counters[3], tree.hierarchy[1], tree.hierarchy[2], tree.hierarchy[3], tree.hierarchy[4]);
		ASSERT_GT(flat.counters[2], 0u) << "前提: 相 1 で描くクラスタがある";
		ASSERT_GT(flat.counters[3], 0u) << "前提: 相 2 で復活するクラスタがある";
		EXPECT_LT(tree.hierarchy[1], flat.counters[1]) << "木が枝を捨てていない";
		EXPECT_EQ(tree.counters[1], flat.counters[1]) << "予約総数";
		EXPECT_EQ(tree.counters[2], flat.counters[2]) << "相 1 の生存数";
		EXPECT_EQ(tree.counters[3], flat.counters[3]) << "相 2 の復活数";
		EXPECT_EQ(tree.counters[4], flat.counters[4]) << "HW 担当の数";
		EXPECT_EQ(tree.hierarchy[4], flat.counters[3]) << "木の復活の一覧の件数";
		EXPECT_EQ(0, std::memcmp(tree.args2, flat.args2, 12)) << "相 2 の起動引数";
		EXPECT_TRUE(tree.list == flat.list) << "密リスト(相 1 + 相 2 の追記)の並び";
		std::printf("[hierarchytwophase] ノードの遮蔽: 退避したノード %u / 相 2 の仕事 %u・復活 %u\n", node.hierarchy[5], node.hierarchy[1], node.hierarchy[4]);
		EXPECT_GT(node.hierarchy[5], 0u) << "前提: 相 1 でノードを退避した";
		EXPECT_EQ(tree.hierarchy[5], 0u) << "ノードの遮蔽を切ったときは退避しない";
		EXPECT_EQ(node.counters[1], tree.counters[1]) << "ノードの遮蔽: 予約総数";
		EXPECT_EQ(node.counters[2], tree.counters[2]) << "ノードの遮蔽: 相 1 の生存数";
		EXPECT_EQ(node.counters[3], tree.counters[3]) << "ノードの遮蔽: 相 2 の復活数";
		EXPECT_EQ(node.counters[4], tree.counters[4]) << "ノードの遮蔽: HW 担当の数";
		EXPECT_EQ(node.hierarchy[4], tree.hierarchy[4]) << "ノードの遮蔽: 復活の一覧の件数";
		EXPECT_EQ(0, std::memcmp(node.args2, tree.args2, 12)) << "ノードの遮蔽: 相 2 の起動引数";
		EXPECT_TRUE(node.list == tree.list) << "ノードの遮蔽: 密リスト(相 1 + 相 2 の追記)の並び";

		for (const MeshHandle grid : grids)
		{
			meshes.ReleaseMesh(grid);
		}
		occMeshes.ReleaseMesh(occ);
		_device->WaitIdle();
		gridResource.Destroy(*_device);
	}

	/**
	* ページ化メッシュ(根だけ常駐)でも、木の経路(0 / 2 / 1)は描く集合・要求ページ・使用ページが従来と一致する
	* (Docs/Design/MeshletHierarchyCull.md §4)。ページ化で「粗すぎ」の刈り込みを有効にすると、未常駐の細部の代わりに描く粗いクラスタが
	* 消える(= この比較が落ちる)。LOD の誤差 1 px(細部を要求する)と閾値 0(最細を望む = LOD 固定のページ化と同じ切り口)の両方で比べる。
	*/
	TEST_F(MeshletVisBufferTest, PagedHierarchyCullMatchesFlatCullAndRequests)
	{
		// 前半は根だけ、後半は要求した全ページを返す(実ストリーマ経由の常駐遷移を検証する)。
		class TestPageSource final : public IMeshPageSource
		{
		public:
			TestPageSource(std::vector<std::byte> bytes, const size_t pageCount) : _bytes{ std::move(bytes) }, _pending(pageCount) {}
			void Request(const uint32_t page, const uint64_t offset, const uint32_t size) override
			{
				ASSERT_LT(page, _pending.size());
				ASSERT_LE(offset + size, _bytes.size());
				_pending[page].assign(_bytes.begin() + static_cast<std::ptrdiff_t>(offset),
					_bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
			}
			[[nodiscard]] Poll TryTake(const uint32_t page, std::vector<std::byte>& out) override
			{
				if (page >= _pending.size() || _pending[page].empty()) return Poll::Failed;
				out = std::move(_pending[page]);
				return Poll::Ready;
			}
			void Cancel(const uint32_t page) override { if (page < _pending.size()) _pending[page].clear(); }
		private:
			std::vector<std::byte> _bytes;
			std::vector<std::vector<std::byte>> _pending;
		};
		for (const bool zeroErrors : { false, true })
		{
			SCOPED_TRACE(zeroErrors ? "誤差 0 の祖先を持つ DAG / 明示 LOD0" : "通常の DAG cut");
			RenderMeshData meshData{ MakeBumpyGrid(96) };
			BuildMeshlets(meshData);
			ASSERT_FALSE(meshData.meshletHierarchy.empty()) << "前提: 木を持つ";
			if (zeroErrors)
			{
				// 形状や段構造は固定し、合法な誤差 0 の DAG を作る。閾値 0 と LOD0 固定を混同すると落ちる。
				for (MeshletCullInfo& cullInfo : meshData.meshletCullInfo)
				{
					cullInfo.lodError = 0.0f;
					if (cullInfo.parentError < 1e30f) cullInfo.parentError = 0.0f;
				}
				const uint32_t nodeOffset{ meshlet_hierarchy::NodesWordOffset(meshData.meshletHierarchy[0]) };
				for (uint32_t n = 0; n < meshData.meshletHierarchy[1]; ++n)
				{
					const uint32_t offset{ nodeOffset + n * meshlet_hierarchy::kNodeWords };
					if (std::bit_cast<float>(meshData.meshletHierarchy[offset + 4]) < 1e30f) meshData.meshletHierarchy[offset + 4] = 0;
					meshData.meshletHierarchy[offset + 5] = 0;
				}
			}
			const zen::test::TempDirectory scratch{ "ZenPagedHierarchyCull" };
			const std::filesystem::path file{ scratch / "paged.znasset" };
			MeshWriteOptions writeOptions{};
			writeOptions.enableStreaming = true;
			writeOptions.streamingRootBudgetBytes = 8u * 1024u;
			ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), meshData, writeOptions));
			LoadedRenderMesh loaded{};
			ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
			ASSERT_TRUE(loaded.view.streaming.paged) << "前提: ページ化される";
			ASSERT_FALSE(loaded.view.meshletHierarchy.empty()) << "前提: ページ化の後も木を持つ";
			std::vector<std::byte> pageBytes;
			ASSERT_TRUE(ReadAssetBulkChunk(file.u8string().c_str(), loaded.pageChunk, pageBytes));

			MeshStreamer::Config config{};
			config.rootPoolBytes = 1ull << 20;
			config.pagePoolBytes = loaded.view.streaming.pages.size() * uint64_t{ MeshStreamer::kSlotBytes };
			config.maxLoadsInFlight = static_cast<uint32_t>(loaded.view.streaming.pages.size());
			config.pageTableCapacity = 4096;
			config.requestCapacity = 4096;
			MeshStreamer streamer{ *_device, config };
			ASSERT_TRUE(streamer.IsAvailable());
			std::string error;
			StaticMeshRenderResource paged{ StaticMeshRenderResource::CreatePaged(*_device, *_uploads, streamer, loaded.view,
				std::make_shared<TestPageSource>(std::move(pageBytes), loaded.view.streaming.pages.size()), &error, u8"PagedHierarchyGrid") };
			ASSERT_TRUE(paged.IsValid()) << error;
			ASSERT_NE(paged.MeshletHierarchyOffsetBytes(), 0u) << "木が根ブロックの後に置かれていない";
			_uploads->Flush();
			{
				// 根ブロックをプールへ置く(フレームの最初のグラフのコピー)。
				streamer.BeginFrame();
				RenderGraph graph{ *_device, *_pool };
				streamer.AddUploadPasses(graph);
				graph.Compile();
				_device->WaitCpu(graph.Execute());
			}

			MeshFeature meshes{ *_device };
			std::vector<MeshHandle> handles{};
			for (uint32_t i = 0; i < 24; ++i)
			{
				// 距離と大きさを変える = 近いものは細部(未常駐)を望み、遠いものは根で足りる。
				const float scale{ 0.3f + 0.2f * static_cast<float>(i % 4) };
				handles.push_back(meshes.AcquireMesh(paged, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ scale, scale, scale }, Quaternion::Identity,
					Vector3f{ -2.5f + 1.0f * static_cast<float>(i % 6), -1.5f + 1.0f * static_cast<float>(i / 6), 2.0f + 0.7f * static_cast<float>(i % 5) })));
			}
			MeshletScene scene{ *_device, &streamer };
			scene.Update(meshes);
			const uint32_t capacity{ scene.VisibleMeshletCapacity() };
			ASSERT_GT(capacity, 0u);

			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
			const Matrix44f viewProj{ viewToClip * worldToView };
			float m[16];
			std::memcpy(m, &viewToClip, sizeof(m));

			struct Result
			{
				uint32_t counters[8]{};
				uint32_t hierarchy[4]{};
				uint32_t requestCount{ 0 };
				std::vector<uint64_t> visible{};  // {インスタンス, クラスタ}(整列)
				std::vector<uint64_t> requests{}; // {streamKey, page}(整列)
				std::vector<uint64_t> uses{};
			};
			constexpr uint32_t kFeedbackHeaderBytes{ 16 };
			constexpr uint32_t kFeedbackRecordBytes{ 12 };
			const auto run = [&](const uint32_t hierarchyCull, const float lodPixelThreshold, const bool clusterLodEnabled)
			{
				streamer.BeginFrame(); // 要求の印のフレーム番号を進める(同じページの要求を毎回出す)
				MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
				RenderGraph graph{ *_device, *_pool };
				streamer.AddUploadPasses(graph);
				MeshletCullViewParams v{};
				if (!zeroErrors) BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
				v.coneCullEnabled = !zeroErrors;
				v.clusterLodEnabled = clusterLodEnabled;
				v.cameraPos = CameraPositionFromWorldToView(worldToView);
				v.viewForward = CameraForwardFromWorldToView(worldToView);
				v.lodScale = 0.5f * 512.0f * m[5];
				v.lodPixelThreshold = lodPixelThreshold;
				v.hierarchyCull = hierarchyCull;
				v.streamingFeedback = streamer.BeginFeedback(graph);
				EXPECT_TRUE(v.streamingFeedback.IsValid()) << "前提: 要求を出す(r.MeshStreaming が有効)";
				const MeshletCullOutputs outs{ cull.AddPasses(graph, scene, v) };
				const uint64_t listBytes{ uint64_t{ capacity } * 8 };
				const uint64_t requestBytes{ Math::AlignUp(uint64_t{ kFeedbackHeaderBytes } + uint64_t{ v.streamingFeedback.requestCapacity } * kFeedbackRecordBytes, 16) };
				const uint64_t useBytes{ Math::AlignUp(uint64_t{ kFeedbackHeaderBytes } + uint64_t{ v.streamingFeedback.useCapacity } * kFeedbackRecordBytes, 16) };
				const uint64_t total{ listBytes + 48 + requestBytes + useBytes };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = total,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"PagedHierarchyReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PagedHierarchyReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = total, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData
				{
					RGBufferReadAccess list{};
					RGBufferReadAccess counters{};
					RGBufferReadAccess hierarchy{};
					RGBufferReadAccess requests{};
					RGBufferReadAccess uses{};
				};
				graph.AddComputePass<CopyData>(u8"PagedHierarchyCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.list = builder.Read(outs.visibleList, rhi::PipelineAccess::CopySrc);
						data.counters = builder.Read(outs.counters, rhi::PipelineAccess::CopySrc);
						if (outs.hierarchyCounters.IsValid())
						{
							data.hierarchy = builder.Read(outs.hierarchyCounters, rhi::PipelineAccess::CopySrc);
						}
						data.requests = builder.Read(v.streamingFeedback.requestList, rhi::PipelineAccess::CopySrc);
						data.uses = builder.Read(v.streamingFeedback.useList, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, listBytes, requestBytes, useBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, listBytes);
						ctx.CopyBuffer(readback, listBytes, registry.GetBuffer(data.counters), 0, 32);
						if (data.hierarchy.IsValid())
						{
							ctx.CopyBuffer(readback, listBytes + 32, registry.GetBuffer(data.hierarchy), 0, 16);
						}
						ctx.CopyBuffer(readback, listBytes + 48, registry.GetBuffer(data.requests), 0, requestBytes);
						ctx.CopyBuffer(readback, listBytes + 48 + requestBytes, registry.GetBuffer(data.uses), 0, useBytes);
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				Result r{};
				const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				std::memcpy(r.counters, bytes + listBytes, 32);
				if (outs.hierarchyCounters.IsValid())
				{
					std::memcpy(r.hierarchy, bytes + listBytes + 32, 16);
				}
				const auto* list{ reinterpret_cast<const uint32_t*>(bytes) };
				const uint32_t live{ (std::min)(r.counters[2], capacity) };
				for (uint32_t i = 0; i < live; ++i)
				{
					r.visible.push_back((uint64_t{ list[i * 2] } << 32) | list[i * 2 + 1]);
				}
				const auto readRecords = [](const uint8_t* block, const uint32_t capacityRecords, std::vector<uint64_t>& out)
				{
					uint32_t count{ 0 };
					std::memcpy(&count, block, 4);
					const uint32_t stored{ (std::min)(count, capacityRecords) };
					for (uint32_t i = 0; i < stored; ++i)
					{
						uint32_t record[2];
						std::memcpy(record, block + kFeedbackHeaderBytes + static_cast<size_t>(i) * kFeedbackRecordBytes, 8);
						out.push_back((uint64_t{ record[0] } << 32) | record[1]);
					}
					std::sort(out.begin(), out.end());
					return count;
				};
				r.requestCount = readRecords(bytes + listBytes + 48, v.streamingFeedback.requestCapacity, r.requests);
				(void)readRecords(bytes + listBytes + 48 + requestBytes, v.streamingFeedback.useCapacity, r.uses);
				std::sort(r.visible.begin(), r.visible.end());
				_device->DestroyBuffer(readback);
				return r;
			};
			const auto* cullInfos{ reinterpret_cast<const MeshletCullInfo*>(loaded.view.streaming.rootBlock.data()
				+ loaded.view.streaming.root.cullInfoOffset) };
			const auto expectedFinest = [&](const bool allResident)
			{
				std::vector<uint64_t> expected;
				for (uint32_t instance = 0; instance < handles.size(); ++instance)
				{
					for (uint32_t cluster = 0; cluster < loaded.view.streaming.clusterCount; ++cluster)
					{
						const uint32_t self{ std::bit_cast<uint32_t>(cullInfos[cluster]._pad0) };
						const uint32_t child{ std::bit_cast<uint32_t>(cullInfos[cluster]._pad1) };
						const bool leaf{ child == kMeshStreamingNoChild };
						if (allResident ? leaf : self == kMeshStreamingNoPage && (leaf || child != kMeshStreamingNoPage))
						{
							expected.push_back((uint64_t{ instance } << 32) | cluster);
						}
					}
				}
				return expected;
			};
			std::vector<uint64_t> finestPages;
			const uint32_t streamKey{ streamer.StreamKeyOf(paged.StreamingHandle()) };
			for (uint32_t cluster = 0; cluster < loaded.view.streaming.clusterCount; ++cluster)
			{
				const uint32_t self{ std::bit_cast<uint32_t>(cullInfos[cluster]._pad0) };
				if (std::bit_cast<uint32_t>(cullInfos[cluster]._pad1) == kMeshStreamingNoChild && self != kMeshStreamingNoPage)
				{
					finestPages.push_back((uint64_t{ streamKey } << 32) | self);
				}
			}
			std::sort(finestPages.begin(), finestPages.end());
			finestPages.erase(std::unique(finestPages.begin(), finestPages.end()), finestPages.end());
			for (const float threshold : { 1.0f, 0.0f })
			{
				SCOPED_TRACE(threshold > 0.0f ? "LOD 誤差 1 px" : "閾値 0(最細を望む)");
				const Result base{ run(0, threshold, !zeroErrors) };
				const Result all{ run(2, threshold, !zeroErrors) };
				const Result pruned{ run(1, threshold, !zeroErrors) };
				std::printf("[pagedhierarchy] 閾値 %.0f: 予約 %u / 生存 %u / 要求 %u / 仕事 %u→%u\n", threshold, base.counters[1], base.counters[2],
					base.requestCount, all.hierarchy[1], pruned.hierarchy[1]);
				ASSERT_GT(base.counters[2], 0u) << "前提: 描くクラスタがある";
				ASSERT_GT(base.requestCount, 0u) << "前提: 未常駐の細部を要求する";
				ASSERT_LE(base.requestCount, config.requestCapacity) << "前提: 要求があふれない";
				if (zeroErrors)
				{
					EXPECT_EQ(base.visible, expectedFinest(false)) << "未常駐時は根の中で最細の切り口を描く";
					EXPECT_EQ(base.requests, finestPages) << "誤差 0 の祖先でも未常駐の LOD0 ページを全て要求する";
				}
				EXPECT_EQ(all.hierarchy[1], base.counters[1]) << "枝を捨てない木の経路は予約した全スロットを判定する";
				EXPECT_GT(pruned.hierarchy[1], 0u) << "木の経路を通っていない";
				if (threshold > 0.0f && !zeroErrors)
				{
					EXPECT_LT(pruned.hierarchy[1], base.counters[1]) << "細かすぎの枝が捨てられていない";
				}
				for (const Result* r : { &all, &pruned })
				{
					EXPECT_EQ(r->counters[2], base.counters[2]) << "生存数";
					EXPECT_TRUE(r->visible == base.visible) << "描く {インスタンス, クラスタ} の集合";
					EXPECT_EQ(r->requestCount, base.requestCount) << "要求の数";
					EXPECT_TRUE(r->requests == base.requests) << "要求ページの集合";
					EXPECT_TRUE(r->uses == base.uses) << "使用ページの集合";
				}
			}
			if (zeroErrors)
			{
				// GPU が要求した LOD0 ページだけを投入する。途中の祖先はストリーマの依存展開で入る。
				std::vector<MeshStreamingFeedbackRecord> requested;
				for (const uint64_t page : finestPages)
				{
					requested.push_back({ streamKey, static_cast<uint32_t>(page), 0.0f });
				}
				streamer.SubmitFeedback({}, { requested.data(), requested.size() }, false, false, streamer.FeedbackFrame());
				for (uint32_t frame = 0; frame < 4; ++frame)
				{
					streamer.BeginFrame();
					RenderGraph graph{ *_device, *_pool };
					streamer.AddUploadPasses(graph);
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				ASSERT_EQ(streamer.GetStats().policy.residentPages, loaded.view.streaming.pages.size()) << "LOD0 と全祖先が常駐した前提";
				for (const uint32_t hierarchyMode : { 0u, 1u, 2u })
				{
					const Result finest{ run(hierarchyMode, 1.0f, false) };
					EXPECT_EQ(finest.visible, expectedFinest(true)) << "全常駐なら LOD0 だけを描く。ゼロ誤差祖先は描かない";
					EXPECT_TRUE(finest.requests.empty());
					EXPECT_EQ(finest.uses, finestPages);
				}
			}
			for (const MeshHandle handle : handles)
			{
				meshes.ReleaseMesh(handle);
			}
			_device->WaitIdle();
			paged.Destroy(*_device);
		}
	}

	/**
	* ノードの遮蔽のモード 2(MeshletHierarchyCull.md §9.4): 遮蔽物の奥で相 1・相 2 とも隠れたままのページ化メッシュも、常駐ページに使用の印が
	* 付き続ける(隠れている間に追い出されない)。モード 0(クラスタで判定 = 遮蔽の前に印を出す)の使用ページを全て含み、描く集合は同じ。
	* 印を付けないモード 3 では、隠れたメッシュのページが使用から抜ける(= この比較が落ちる側の確認)。
	*/
	TEST_F(MeshletVisBufferTest, PagedNodeOcclusionKeepsHiddenPagesInUse)
	{
		class AllPagesSource final : public IMeshPageSource
		{
		public:
			AllPagesSource(std::vector<std::byte> bytes, const size_t pageCount) : _bytes{ std::move(bytes) }, _pending(pageCount) {}
			void Request(const uint32_t page, const uint64_t offset, const uint32_t size) override
			{
				ASSERT_LT(page, _pending.size());
				ASSERT_LE(offset + size, _bytes.size());
				_pending[page].assign(_bytes.begin() + static_cast<std::ptrdiff_t>(offset),
					_bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
			}
			[[nodiscard]] Poll TryTake(const uint32_t page, std::vector<std::byte>& out) override
			{
				if (page >= _pending.size() || _pending[page].empty()) return Poll::Failed;
				out = std::move(_pending[page]);
				return Poll::Ready;
			}
			void Cancel(const uint32_t page) override { if (page < _pending.size()) _pending[page].clear(); }
		private:
			std::vector<std::byte> _bytes;
			std::vector<std::vector<std::byte>> _pending;
		};
		RenderMeshData meshData{ MakeBumpyGrid(96) };
		BuildMeshlets(meshData);
		ASSERT_FALSE(meshData.meshletHierarchy.empty()) << "前提: 木を持つ";
		const zen::test::TempDirectory scratch{ "ZenPagedNodeOcclusion" };
		const std::filesystem::path file{ scratch / "paged.znasset" };
		MeshWriteOptions writeOptions{};
		writeOptions.enableStreaming = true;
		writeOptions.streamingRootBudgetBytes = 8u * 1024u;
		ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), meshData, writeOptions));
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		ASSERT_TRUE(loaded.view.streaming.paged) << "前提: ページ化される";
		std::vector<std::byte> pageBytes;
		ASSERT_TRUE(ReadAssetBulkChunk(file.u8string().c_str(), loaded.pageChunk, pageBytes));
		MeshStreamer::Config config{};
		config.rootPoolBytes = 1ull << 20;
		config.pagePoolBytes = loaded.view.streaming.pages.size() * uint64_t{ MeshStreamer::kSlotBytes };
		config.maxLoadsInFlight = static_cast<uint32_t>(loaded.view.streaming.pages.size());
		config.pageTableCapacity = 4096;
		config.requestCapacity = 4096;
		MeshStreamer streamer{ *_device, config };
		ASSERT_TRUE(streamer.IsAvailable());
		std::string error;
		StaticMeshRenderResource paged{ StaticMeshRenderResource::CreatePaged(*_device, *_uploads, streamer, loaded.view,
			std::make_shared<AllPagesSource>(std::move(pageBytes), loaded.view.streaming.pages.size()), &error, u8"PagedNodeOcclusionGrid") };
		ASSERT_TRUE(paged.IsValid()) << error;
		RenderMeshData quadData{ MakeQuadMesh() };
		BuildMeshlets(quadData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, quadData, u8"PagedNodeOcclusionOccluder");
		_uploads->Flush();
		{
			streamer.BeginFrame();
			RenderGraph graph{ *_device, *_pool };
			streamer.AddUploadPasses(graph);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}
		// 全ページを常駐させる(ページ = 印の対象)。
		const uint32_t streamKey{ streamer.StreamKeyOf(paged.StreamingHandle()) };
		std::vector<MeshStreamingFeedbackRecord> requested;
		for (uint32_t page = 0; page < loaded.view.streaming.pages.size(); ++page)
		{
			requested.push_back({ streamKey, page, 0.0f });
		}
		streamer.SubmitFeedback({}, { requested.data(), requested.size() }, false, false, streamer.FeedbackFrame());
		for (uint32_t frame = 0; frame < 4; ++frame)
		{
			streamer.BeginFrame();
			RenderGraph graph{ *_device, *_pool };
			streamer.AddUploadPasses(graph);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}
		ASSERT_EQ(streamer.GetStats().policy.residentPages, loaded.view.streaming.pages.size()) << "前提: 全ページが常駐";

		// 画面を覆う遮蔽物(z = 0.5。ページ化しない)と、その奥のページ化の格子 6 つ(相 1・相 2 とも隠れたまま)。見える格子を置かない =
		// 使用ページは全部が隠れた格子のもの(同じメッシュを共有するので、見える格子があると隠れた格子のページと区別できない)。
		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		const MeshHandle occluder{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 20.0f, 20.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.5f })) };
		for (uint32_t i = 0; i < 6; ++i)
		{
			handles.push_back(meshes.AcquireMesh(paged, { MakeDefaultBinding() }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 0.25f, 0.25f, 0.25f }, Quaternion::Identity,
				Vector3f{ -1.2f + 2.4f * static_cast<float>(i % 2), -0.6f + 0.6f * static_cast<float>(i / 2), 4.0f + 0.5f * static_cast<float>(i) })));
		}
		MeshletScene scene{ *_device, &streamer };
		scene.Update(meshes);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		ASSERT_GT(capacity, 0u);

		constexpr uint32_t kSize{ 64 };
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));

		struct Result
		{
			uint32_t counters[8]{};
			uint32_t hierarchy[8]{};
			std::vector<uint64_t> visible{}; // 密リスト [0, n1 + n2)(整列)
			std::vector<uint64_t> uses{};    // {streamKey, page}(整列)
			uint32_t requestCount{ 0 };
		};
		constexpr uint32_t kFeedbackHeaderBytes{ 16 };
		constexpr uint32_t kFeedbackRecordBytes{ 12 };
		const auto run = [&](const uint32_t nodeOcclusion)
		{
			streamer.BeginFrame(); // 印のフレーム番号を進める
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			HzbPass prevHzbPass{ *_device, *_shaders, *_psoCache };
			HzbPass phase1Hzb{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			streamer.AddUploadPasses(graph);
			const auto makeView = [&](const RGTextureHandle hzb, const uint32_t mips)
			{
				MeshletCullViewParams v{};
				BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
				v.cameraPos = CameraPositionFromWorldToView(worldToView);
				v.viewForward = CameraForwardFromWorldToView(worldToView);
				v.lodScale = 0.5f * static_cast<float>(kSize) * m[5];
				v.lodPixelThreshold = 0.0f; // 最細を望む = 隠れた格子の使用ページは細部のページ(根の木のクラスタは根ブロック = ページ無し)
				v.clusterLodEnabled = true;
				v.prevViewProj = viewProj;
				v.hzb = hzb;
				v.hzbWidth = HzbPass::HalfDimension(kSize);
				v.hzbHeight = HzbPass::HalfDimension(kSize);
				v.hzbMipCount = mips;
				v.occlusionEnabled = hzb.IsValid();
				v.occlusionMinHzbTexels = 1;
				v.hierarchyCull = 1;
				v.hierarchyNodeOcclusion = nodeOcclusion;
				return v;
			};
			// 前のフレーム(遮蔽なし)の深度 → 前フレームの Hi-Z。
			const MeshletCullOutputs prevCull{ cull.AddPasses(graph, scene, makeView(RGTextureHandle{}, 0)) };
			const VisBufferOutput prevVis{ visBuffer.AddPass(graph, kSize, kSize, scene, prevCull, viewProj) };
			const HzbResult prevHzb{ prevHzbPass.AddPass(graph, prevVis.depth, kSize, kSize) };
			// 相 1(二相・印を出す)→ 相 1 の深度の Hi-Z → 相 2。
			MeshletCullViewParams phase1View{ makeView(prevHzb.texture, prevHzb.mipLevels) };
			phase1View.twoPhaseDeferred = true;
			phase1View.streamingFeedback = streamer.BeginFeedback(graph);
			EXPECT_TRUE(phase1View.streamingFeedback.IsValid());
			const MeshletCullOutputs cull1{ cull.AddPasses(graph, scene, phase1View) };
			const VisBufferOutput vis1{ visBuffer.AddPass(graph, kSize, kSize, scene, cull1, viewProj) };
			const HzbResult hzb1{ phase1Hzb.AddPass(graph, vis1.depth, kSize, kSize) };
			const MeshletDeferredCullOutputs deferredOut{ cull.AddDeferredCullPass(graph, scene, cull1, makeView(hzb1.texture, hzb1.mipLevels)) };
			EXPECT_TRUE(deferredOut.meshDispatchArgs.IsValid());
			const uint64_t listBytes{ uint64_t{ capacity } * 8 };
			const uint64_t useBytes{ Math::AlignUp(uint64_t{ kFeedbackHeaderBytes } + uint64_t{ phase1View.streamingFeedback.useCapacity } * kFeedbackRecordBytes, 16) };
			const uint64_t total{ listBytes + 32 + 32 + 16 + useBytes };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = total,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"PagedNodeOcclusionReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PagedNodeOcclusionReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = total, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGBufferReadAccess list{}; RGBufferReadAccess counters{}; RGBufferReadAccess hierarchy{}; RGBufferReadAccess requests{}; RGBufferReadAccess uses{}; };
			graph.AddComputePass<CopyData>(u8"PagedNodeOcclusionCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.list = builder.Read(cull1.visibleList, rhi::PipelineAccess::CopySrc); // 相 2 の追記の後
					data.counters = builder.Read(cull1.counters, rhi::PipelineAccess::CopySrc);
					data.hierarchy = builder.Read(cull1.hierarchyCounters, rhi::PipelineAccess::CopySrc);
					data.requests = builder.Read(phase1View.streamingFeedback.requestList, rhi::PipelineAccess::CopySrc);
					data.uses = builder.Read(phase1View.streamingFeedback.useList, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, listBytes, useBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.list), 0, listBytes);
					ctx.CopyBuffer(readback, listBytes, registry.GetBuffer(data.counters), 0, 32);
					ctx.CopyBuffer(readback, listBytes + 32, registry.GetBuffer(data.hierarchy), 0, 32);
					ctx.CopyBuffer(readback, listBytes + 64, registry.GetBuffer(data.requests), 0, 16);
					ctx.CopyBuffer(readback, listBytes + 80, registry.GetBuffer(data.uses), 0, useBytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			Result r{};
			const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			std::memcpy(r.counters, bytes + listBytes, 32);
			std::memcpy(r.hierarchy, bytes + listBytes + 32, 32);
			std::memcpy(&r.requestCount, bytes + listBytes + 64, 4);
			const auto* list{ reinterpret_cast<const uint32_t*>(bytes) };
			const uint32_t n{ (std::min)(r.counters[2] + r.counters[3], capacity) };
			for (uint32_t i = 0; i < n; ++i)
			{
				r.visible.push_back((uint64_t{ list[i * 2] } << 32) | list[i * 2 + 1]);
			}
			std::sort(r.visible.begin(), r.visible.end());
			uint32_t useCount{ 0 };
			std::memcpy(&useCount, bytes + listBytes + 80, 4);
			const uint32_t stored{ (std::min)(useCount, phase1View.streamingFeedback.useCapacity) };
			for (uint32_t i = 0; i < stored; ++i)
			{
				uint32_t record[2];
				std::memcpy(record, bytes + listBytes + 80 + kFeedbackHeaderBytes + static_cast<size_t>(i) * kFeedbackRecordBytes, 8);
				r.uses.push_back((uint64_t{ record[0] } << 32) | record[1]);
			}
			std::sort(r.uses.begin(), r.uses.end());
			_device->DestroyBuffer(readback);
			return r;
		};
		const Result base{ run(0) };
		const Result stamped{ run(2) };
		const Result unstamped{ run(3) };
		std::printf("[pagednodeocclusion] 描く %zu / 使用ページ: 0 = %zu・2 = %zu・3 = %zu / 退避ノード 2 = %u・3 = %u\n", base.visible.size(),
			base.uses.size(), stamped.uses.size(), unstamped.uses.size(), stamped.hierarchy[5], unstamped.hierarchy[5]);
		std::printf("[pagednodeocclusion] モード 0: 予約 %u・相 1 生存 %u・復活 %u・木の仕事 %u・退避クラスタ %u\n", base.counters[1], base.counters[2],
			base.counters[3], base.hierarchy[1], base.hierarchy[3]);
		std::printf("[pagednodeocclusion] モード 2: 相 1 生存 %u・復活 %u・仕事 %u・退避クラスタ %u・葉 %u\n", stamped.counters[2], stamped.counters[3],
			stamped.hierarchy[1], stamped.hierarchy[3], stamped.hierarchy[0]);
		ASSERT_FALSE(base.visible.empty()) << "前提: 描くクラスタがある";
		ASSERT_FALSE(base.uses.empty()) << "前提: 使用の印が出る";
		ASSERT_GT(stamped.hierarchy[5], 0u) << "前提: 相 1 でノードを退避した";
		EXPECT_TRUE(stamped.visible == base.visible) << "描く集合はモード 0 と同じ";
		EXPECT_TRUE(unstamped.visible == base.visible) << "描く集合はモード 0 と同じ(印なし)";
		EXPECT_TRUE(std::includes(stamped.uses.begin(), stamped.uses.end(), base.uses.begin(), base.uses.end()))
			<< "モード 2 の使用ページがモード 0 の使用ページを含まない(隠れたページ化メッシュのページが追い出されうる)";
		EXPECT_FALSE(std::includes(unstamped.uses.begin(), unstamped.uses.end(), base.uses.begin(), base.uses.end()))
			<< "前提: 印なし(モード 3)では隠れたメッシュのページが使用から抜ける(この比較が失敗を拾える)";
		EXPECT_EQ(base.requestCount, 0u) << "全常駐 = 要求は無い";

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		meshes.ReleaseMesh(occluder);
		_device->WaitIdle();
		paged.Destroy(*_device);
	}

	TEST_F(MeshletVisBufferTest, PerspectiveViewCullsAndResolvesGolden)
	{
		// 実運用と同じ構成: PerspectiveInfiniteReverseRh + 実カメラ view + BuildMeshletFrustumPlanes +
		// LOD 閾値有効(1px)。カメラ(0,0,-2)が +Z を向き、z=0.5 のクアッドを見る。
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferTestQuadPersp");
		_uploads->Flush();

		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f /*60°*/, 1.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		EXPECT_NEAR(view.cameraPos.GetZ(), -2.0f, 1e-4f);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * 64.0f * m[5];
		view.lodPixelThreshold = 1.0f;

		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"PerspResolveMaterial" }) };
		GpuMaterial redMaterial{};
		redMaterial.baseColor[0] = 1.0f;
		redMaterial.baseColor[1] = 0.0f;
		redMaterial.baseColor[2] = 0.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), &redMaterial, sizeof(redMaterial));

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
		const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };
		const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis,
			viewProj, view.cameraPos, MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };

		const rhi::BufferHandle countReadback{ _device->CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"PerspCountReadback" }) };
		const rhi::BufferHandle pixelReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"PerspPixelReadback" }) };
		const RGBufferHandle countHandle{ graph.ImportBuffer(u8"PerspCountReadback", countReadback,
			rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		const RGBufferHandle pixelHandle{ graph.ImportBuffer(u8"PerspPixelReadback", pixelReadback,
			rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct PerspReadbackPassData
		{
			RGBufferReadAccess counters{};
			RGTextureSRV baseColor{};
		};
		graph.AddComputePass<PerspReadbackPassData>(u8"PerspReadbackCopy",
			[&](ComputePassBuilder& builder, PerspReadbackPassData& data)
			{
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(countHandle, rhi::PipelineAccess::CopyDst);
				(void)builder.Write(pixelHandle, rhi::PipelineAccess::CopyDst);
			},
			[countReadback, pixelReadback, texture = gbuffer.baseColor](
				const RenderGraphRegistry& registry, const PerspReadbackPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(countReadback, 0, registry.GetBuffer(data.counters), 0, 16);
				ctx.CopyTextureToBuffer(pixelReadback, 0, registry.GetTexture(texture), 0, 0);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		uint32_t counters[4]{};
		std::memcpy(counters, _device->GetMappedAddress(countReadback), sizeof(counters));
		EXPECT_EQ(counters[0], 1u) << "実フラスタムでインスタンス可視";
		EXPECT_EQ(counters[1], 1u) << "実フラスタムでメッシュレット可視";

		const uint8_t* pixels{ static_cast<const uint8_t*>(_device->GetMappedAddress(pixelReadback)) };
		const uint8_t* center{ pixels + 32 * 256 + 32 * 4 };
		EXPECT_EQ(center[2], 255u) << "R(パースペクティブ経由の中心画素)";
		const uint8_t* corner{ pixels + 2 * 256 + 2 * 4 };
		EXPECT_EQ(corner[2], 0u) << "背景は discard";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(pixelReadback);
		_device->DestroyBuffer(countReadback);
		_device->DestroyBuffer(materialParams);
	}

	/**
	* **コンピュートリゾルブの画素圧縮**(128px タイル × 2×2 quad × バケット毎 DispatchIndirect)の回帰網。
	* 301×203(タイル 3×2 の端数あり・奇数寸法 = 端の quad が画面外にはみ出す)に 2 マテリアル(別バケット)を
	* 並べ、境界を quad の内側(画素 166 | 167)に置く = 1 つの quad が 2 バケットに分かれる。全画素が自分の
	* マテリアル色で 1 回ずつ書かれることを主張する(詰め漏れ = 未書き込み、散布ずれ = 他画素の色)。
	* async compute(r.VisBuffer.ResolveAsync と同じ AsyncComputeScope)でも同じ結果になること。
	*/
	TEST_F(MeshletVisBufferGbvTest, ComputeResolveBinsMixedQuadsAcrossTiles)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ComputeResolveQuad");
		_uploads->Flush();

		constexpr uint32_t kWidth{ 301 };
		constexpr uint32_t kHeight{ 203 };
		constexpr float kBoundaryNdc{ 0.11f }; // 画素 166(ndc 0.1063)= A / 167(0.1130)= B = quad 83 の内側
		// X ミラー(実カメラと同じスクリーン巻き方向 = back cull 契約)。NDC x = -world x。
		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		// A: 全画面(depth 0.5)/ B: NDC x >= 0.11 の側(world x ∈ [-1.2, -0.11]・depth 0.7 = 手前で勝つ)。
		const Matrix44f transformA{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 2.4f, 2.4f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };
		const float widthB{ 1.2f - kBoundaryNdc };
		const Matrix44f transformB{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ widthB, 2.4f, 1.0f }, Quaternion::Identity, Vector3f{ -1.2f + widthB * 0.5f, 0.0f, 0.2f }) };

		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial) * 2,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"ComputeResolveMaterials" }) };
		GpuMaterial materials[2]{};
		materials[0].baseColor[0] = 1.0f; // A = 赤(既定値 0.8 灰が残らないよう全成分を明示)
		materials[0].baseColor[1] = 0.0f;
		materials[0].baseColor[2] = 0.0f;
		materials[1].baseColor[0] = 0.0f; // B = 緑
		materials[1].baseColor[1] = 1.0f;
		materials[1].baseColor[2] = 0.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), materials, sizeof(materials));

		MeshMaterialBinding bindingA{ MakeDefaultBinding() };
		MeshMaterialBinding bindingB{ MakeDistinctBucketBindings(1).front() }; // 別のリゾルブ PSO = 別バケット
		bindingB.paramOffset = sizeof(GpuMaterial);
		MeshFeature meshes{ *_device };
		const MeshHandle handleA{ meshes.AcquireMesh(_resource, { bindingA }, transformA) };
		const MeshHandle handleB{ meshes.AcquireMesh(_resource, { bindingB }, transformB) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.ResolveBuckets().size(), 2u);

		const uint32_t rowPitch{ (kWidth * 4 + 255) / 256 * 256 };
		const auto render = [&](const bool async) -> std::vector<uint8_t>
		{
			MeshletCullViewParams view{};
			for (float(&plane)[4] : view.frustumPlanes)
			{
				plane[3] = 1.0f;
			}
			view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
			view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, kWidth, kHeight, scene, outputs, viewProj) };
			GBufferOutput gbuffer{};
			{
				const RenderGraph::AsyncComputeScope asyncScope{ graph, async };
				gbuffer = resolve.AddPass(graph, kWidth, kHeight, scene, outputs, vis, viewProj, view.cameraPos,
					MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) });
			}
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = uint64_t{ rowPitch } * kHeight,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"ComputeResolveReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ComputeResolveReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = uint64_t{ rowPitch } * kHeight, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			// 行の余白(rowPitch − 幅 × 4 バイト)はコピーが書かない。バッファの元の中身は不定(ヒープは 0 初期化しない)なので、
			// 回ごとに違う値で埋めておく = 余白を比べる誤りが入ったら、必ず落ちる。
			std::memset(_device->GetMappedAddress(readback), async ? 0xAA : 0x55, size_t{ rowPitch } * kHeight);
			struct CopyPassData
			{
				RGTextureSRV baseColor{};
			};
			graph.AddComputePass<CopyPassData>(u8"ComputeResolveCopy",
				[&](ComputePassBuilder& builder, CopyPassData& data)
				{
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, texture = gbuffer.baseColor](
					const RenderGraphRegistry& registry, const CopyPassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(texture), 0, 0);
				});
			graph.Compile();
			const rhi::SyncPoint syncPoint{ graph.Execute() };
			_device->WaitCpu(syncPoint);
			const uint8_t* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			std::vector<uint8_t> pixels(bytes, bytes + size_t{ rowPitch } * kHeight);
			_device->DestroyBuffer(readback);
			return pixels;
		};

		const std::vector<uint8_t> graphicsQueue{ render(false) };
		uint32_t wrong{ 0 };
		uint32_t firstWrongX{ 0 };
		uint32_t firstWrongY{ 0 };
		for (uint32_t y = 0; y < kHeight; ++y)
		{
			for (uint32_t x = 0; x < kWidth; ++x)
			{
				const float ndcX{ (static_cast<float>(x) + 0.5f) / static_cast<float>(kWidth) * 2.0f - 1.0f };
				const bool expectB{ ndcX >= kBoundaryNdc };
				const uint8_t* pixel{ graphicsQueue.data() + size_t{ y } * rowPitch + size_t{ x } * 4 }; // BGRA
				const bool ok{ expectB ? (pixel[1] == 255 && pixel[2] == 0) : (pixel[2] == 255 && pixel[1] == 0) };
				if (!ok && wrong++ == 0)
				{
					firstWrongX = x;
					firstWrongY = y;
				}
			}
		}
		const uint8_t* firstWrong{ graphicsQueue.data() + size_t{ firstWrongY } * rowPitch + size_t{ firstWrongX } * 4 };
		EXPECT_EQ(wrong, 0u) << "最初の不一致画素 (" << firstWrongX << ", " << firstWrongY << ") BGRA = "
			<< int{ firstWrong[0] } << "," << int{ firstWrong[1] } << "," << int{ firstWrong[2] } << "," << int{ firstWrong[3] };
		const uint8_t* mixedA{ graphicsQueue.data() + size_t{ 100 } * rowPitch + 166 * 4 };
		const uint8_t* mixedB{ graphicsQueue.data() + size_t{ 100 } * rowPitch + 167 * 4 };
		EXPECT_EQ(mixedA[2], 255u) << "quad 83 の左画素 = A";
		EXPECT_EQ(mixedB[1], 255u) << "quad 83 の右画素 = B";

		const std::vector<uint8_t> asyncQueue{ render(true) };
		// 比べるのは画素だけ(行の余白はコピーが書かない不定値。丸ごと比べると、ヒープの元の中身しだいで落ちる)。
		uint32_t asyncDiffs{ 0 };
		for (uint32_t y = 0; y < kHeight; ++y)
		{
			const size_t row{ size_t{ y } * rowPitch };
			if (std::memcmp(asyncQueue.data() + row, graphicsQueue.data() + row, size_t{ kWidth } * 4) != 0)
			{
				++asyncDiffs;
			}
		}
		EXPECT_EQ(asyncDiffs, 0u) << "async compute でも同じ G-Buffer(違う行の数)";

		meshes.ReleaseMesh(handleA);
		meshes.ReleaseMesh(handleB);
		_device->DestroyBuffer(materialParams);
	}

	/**
	* リゾルブ PSO はコンピュート。再 cook 前の古い成果物(リゾルブチャンクにピクセルシェーダ)は**無効**を返す
	* (既定マテリアルへ倒すと別マテリアルの見た目になる。無効 = メッシュレット経路に乗せずレガシー描画で正しく描く)。
	*/
	TEST_F(MeshletVisBufferTest, ResolvePipelineRejectsStalePixelShaderCook)
	{
		(void)MakeDefaultBinding(); // _materialShaders を作る
		const rhi::PipelineHandle compute{ _materialShaders->GetOrCreate("resolve-compute-test",
			_shaders->GetBytecode("Passes.VisBufferResolve", "CsVisBufferResolveDefault"), MaterialVertexPath::VisBufferResolve) };
		EXPECT_TRUE(compute.IsValid()) << "コンピュートのリゾルブは PSO になる";
		const rhi::PipelineHandle stale{ _materialShaders->GetOrCreate("resolve-stale-pixel-test",
			_shaders->GetBytecode("Passes.VisBufferRaster", "PsVisBufferRasterMaskedTest"), MaterialVertexPath::VisBufferResolve) };
		EXPECT_FALSE(stale.IsValid()) << "ピクセルシェーダの古い cook は無効(既定マテリアルへ倒さない)";
	}

	/**
	* レガシー描画(非メッシュレット)を**リゾルブより前**に置く契約: ラスタ直後に写した深度と現在の深度が違う画素
	* (= レガシーが Greater テストで勝った画素)と背景(payload 0)はリゾルブが触らない(クリア値/レガシーの値のまま)。
	* ここではレガシーの深度勝ちを「写した深度 = クリア値 0 の別テクスチャ」で模す(クアッドの画素は深度が 0 と違う
	* = レガシー扱い)。G-Buffer は番兵色(青)でクリアしておき、クアッドの画素が青のまま残ることを見る。
	*/
	TEST_F(MeshletVisBufferTest, ComputeResolveSkipsLegacyAndBackgroundPixels)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"ComputeResolveLegacyQuad");
		_uploads->Flush();
		const Matrix44f viewProj{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f::Zero) };

		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"ComputeResolveLegacyMaterial" }) };
		GpuMaterial redMaterial{};
		redMaterial.baseColor[0] = 1.0f;
		redMaterial.baseColor[1] = 0.0f;
		redMaterial.baseColor[2] = 0.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), &redMaterial, sizeof(redMaterial));

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f;
		}
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };
		// 相2 なし = レガシー判定は深度の差だけ / 相2 あり(全画面の相2 payload)= 深度が変わっても相2 の画素はリゾルブ対象。
		for (const bool withPhase2 : { false, true })
		{
			SCOPED_TRACE(withPhase2 ? "phase2" : "no phase2");
			MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
			VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
			VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, viewProj) };

			// 番兵色(青)でクリアした G-Buffer(= レガシー描画がクリア + 自分の画素を書いた後の状態の代わり)。
			const auto makeTarget = [&](const char8_t* name, const rhi::TextureFormat format)
			{
				rhi::TextureDesc desc{};
				desc.width = 64;
				desc.height = 64;
				desc.format = format;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource
					| rhi::TextureUsage::UnorderedAccess;
				return graph.CreateTexture(name, desc);
			};
			GBufferOutput gbuffer{};
			gbuffer.depth = vis.depth;
			gbuffer.baseColor = [&]
			{
				rhi::TextureDesc desc{};
				desc.width = 64;
				desc.height = 64;
				desc.format = kGBufferBaseColorFormat;
				desc.srgb = kGBufferBaseColorSrgb; // 本番の G-Buffer と同じ(PSO の出力形式と合わせる)
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess;
				return graph.CreateTexture(u8"LegacyTestBaseColor", desc);
			}();
			gbuffer.normal = makeTarget(u8"LegacyTestNormal", kGBufferNormalFormat);
			gbuffer.rm = makeTarget(u8"LegacyTestRm", kGBufferRoughnessMetallicFormat);
			gbuffer.emissive = makeTarget(u8"LegacyTestEmissive", kGBufferEmissiveFormat); // G-Buffer3(リゾルブが UAV で書く)
			// 「ラスタ直後の深度」の代わりに、クリア値 0 の深度を写す(クアッドの画素は現在の深度と違う = レガシー扱い)。
			rhi::TextureDesc depthDesc{};
			depthDesc.width = 64;
			depthDesc.height = 64;
			depthDesc.format = kGBufferDepthFormat;
			depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			const RGTextureHandle emptyDepth{ graph.CreateTexture(u8"LegacyTestEmptyDepth", depthDesc) };
			RGTextureHandle phase2Payload{};
			if (withPhase2)
			{
				rhi::TextureDesc payloadDesc{};
				payloadDesc.width = 64;
				payloadDesc.height = 64;
				payloadDesc.format = kVisBufferFormat;
				payloadDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				phase2Payload = graph.CreateTexture(u8"LegacyTestPhase2Payload", payloadDesc);
			}
			struct ClearPassData
			{
				uint32_t unused{ 0 };
			};
			graph.AddRasterPass<ClearPassData>(u8"LegacyTestClear",
				[&](RasterPassBuilder& builder, ClearPassData&)
				{
					const LinearColor sentinel{ 0.0f, 0.0f, 1.0f, 1.0f }; // 青
					builder.UseColorTarget(graph.CreateRTV(gbuffer.baseColor), rhi::RenderTargetAction::Clear_Store, sentinel);
					builder.UseColorTarget(graph.CreateRTV(gbuffer.normal), rhi::RenderTargetAction::Clear_Store, sentinel);
					builder.UseColorTarget(graph.CreateRTV(gbuffer.rm), rhi::RenderTargetAction::Clear_Store, sentinel);
					builder.UseColorTarget(graph.CreateRTV(gbuffer.emissive), rhi::RenderTargetAction::Clear_Store, sentinel);
					builder.UseDepthTarget(graph.CreateDSV(emptyDepth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
					if (phase2Payload.IsValid())
					{
						builder.UseColorTarget(graph.CreateRTV(phase2Payload), rhi::RenderTargetAction::Clear_Store,
							LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f }); // R32_UINT のクリア = 1(非 0 = 相2 の画素)
					}
				},
				[](const RenderGraphRegistry&, const ClearPassData&, rhi::CommandContext&) {});
			const RGTextureHandle captured{ resolve.AddCaptureDepthPass(graph, 64, 64, emptyDepth) };
			const RGTextureHandle legacyMask{ resolve.AddLegacyMaskPass(graph, 64, 64, vis.depth, captured, phase2Payload) };
			// 分類以降は async compute(r.VisBuffer.ResolveAsync と同じ)= 深度を読まないことの確認も兼ねる。
			const RenderGraph::AsyncComputeScope asyncScope{ graph, true };
			resolve.AddResolvePasses(graph, 64, 64, scene, outputs, vis, viewProj, view.cameraPos,
				MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }, 0.0f, gbuffer, legacyMask);

			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 64 * 256,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"LegacyTestReadback" }) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"LegacyTestReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = 64 * 256, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			// G-Buffer3(RGBA16F・row pitch 512B)も読む: リゾルブは baseColor と同じ画素だけを書く(レガシー勝ち・背景は番兵のまま)。
			const rhi::BufferHandle emissiveReadback{ _device->CreateBuffer({ .sizeInBytes = 64 * 512,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"LegacyTestEmissiveReadback" }) };
			const RGBufferHandle emissiveReadbackHandle{ graph.ImportBuffer(u8"LegacyTestEmissiveReadback", emissiveReadback,
				rhi::BufferDesc{ .sizeInBytes = 64 * 512, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyPassData
			{
				RGTextureSRV baseColor{};
				RGTextureSRV emissive{};
			};
			graph.AddComputePass<CopyPassData>(u8"LegacyTestCopy",
				[&](ComputePassBuilder& builder, CopyPassData& data)
				{
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
					data.emissive = builder.Read(graph.CreateSRV(gbuffer.emissive), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					(void)builder.Write(emissiveReadbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, emissiveReadback, texture = gbuffer.baseColor, emissiveTexture = gbuffer.emissive](
					const RenderGraphRegistry& registry, const CopyPassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(texture), 0, 0);
					ctx.CopyTextureToBuffer(emissiveReadback, 0, registry.GetTexture(emissiveTexture), 0, 0);
				});
			graph.Compile();
			const rhi::SyncPoint syncPoint{ graph.Execute() };
			_device->WaitCpu(syncPoint);

			const uint8_t* pixels{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			const uint8_t* center{ pixels + 32 * 256 + 32 * 4 }; // BGRA
			if (!withPhase2)
			{
				EXPECT_EQ(center[0], 255u) << "レガシーが勝った画素はリゾルブが触らない(番兵の青のまま) BGRA = "
					<< int{ center[0] } << "," << int{ center[1] } << "," << int{ center[2] } << "," << int{ center[3] };
				EXPECT_EQ(center[2], 0u) << "リゾルブの赤で上書きされていない";
			}
			else
			{
				// 深度は変わっているが相2 の payload がある = 相2 がレガシーの手前で勝った画素 → リゾルブが書く。
				EXPECT_EQ(center[2], 255u) << "相2 が勝った画素はリゾルブ対象(赤) BGRA = "
					<< int{ center[0] } << "," << int{ center[1] } << "," << int{ center[2] } << "," << int{ center[3] };
				EXPECT_EQ(center[0], 0u);
			}
			const uint8_t* corner{ pixels + 2 * 256 + 2 * 4 };
			EXPECT_EQ(corner[0], 255u) << "背景(payload 0)はリゾルブが触らない(番兵の青のまま)";
			EXPECT_EQ(corner[2], 0u);

			// G-Buffer3: 番兵 = (0,0,1,1)(half の 1.0 = 0x3C00)/ 既定マテリアルのリゾルブ = (0,0,0,1)。
			const auto emissiveAt = [&](const uint32_t x, const uint32_t y, uint16_t out[4])
			{
				std::memcpy(out, static_cast<const uint8_t*>(_device->GetMappedAddress(emissiveReadback)) + y * 512 + x * 8,
					sizeof(uint16_t) * 4);
			};
			constexpr uint16_t kHalfOne{ 0x3C00 };
			uint16_t centerEmissive[4]{};
			emissiveAt(32, 32, centerEmissive);
			EXPECT_EQ(centerEmissive[0], 0u);
			EXPECT_EQ(centerEmissive[1], 0u);
			EXPECT_EQ(centerEmissive[2], withPhase2 ? uint16_t{ 0 } : kHalfOne)
				<< (withPhase2 ? "相2 の画素はリゾルブが G-Buffer3 も書く(エミッシブ 0)" : "レガシー勝ちの画素の G-Buffer3 は番兵のまま");
			EXPECT_EQ(centerEmissive[3], kHalfOne) << "a = AO 1(番兵もリゾルブも 1)";
			uint16_t cornerEmissive[4]{};
			emissiveAt(2, 2, cornerEmissive);
			EXPECT_EQ(cornerEmissive[2], kHalfOne) << "背景の G-Buffer3 はリゾルブが触らない(番兵のまま)";
			_device->DestroyBuffer(emissiveReadback);
			_device->DestroyBuffer(readback);
		}

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(materialParams);
	}

	TEST_F(MeshletVisBufferTest, MultiFrameInFlightIsStable)
	{
		// エディタ実機の再現: 毎フレーム MeshletScene::Update + グラフ再構築を、CPU 待ちなし
		// (フレーム in-flight 重なり・トランジェントプール再利用)で回し、全フレームの中心画素が
		// 安定して描かれることを検証する(ちらつき=いずれかのフレームで欠ける)。
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferStressQuad");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		std::vector<MeshHandle> handles{};
		for (int i = 0; i < 100; ++i) // 重なった 100 インスタンス(atomic 競合も増やす)
		{
			handles.push_back(meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity));
		}

		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"StressMaterial" }) };
		GpuMaterial redMaterial{};
		redMaterial.baseColor[0] = 1.0f;
		std::memcpy(_device->GetMappedAddress(materialParams), &redMaterial, sizeof(redMaterial));

		constexpr uint32_t kFrames{ 32 };
		constexpr uint32_t kFrameBytes{ 64 * 256 }; // 64 行 × rowPitch 256B
		const rhi::BufferHandle pixelReadback{ _device->CreateBuffer({ .sizeInBytes = kFrames * kFrameBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"StressReadback" }) };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
		MeshletScene scene{ *_device };
		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f;
		}
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		rhi::SyncPoint lastSync{};
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			// EngineLoop と同じフレーム進行(リング切替+MaxFramesInFlight 前のフェンス待ち+
			// トランジェントリセット)。これが無いと in-flight 重なりの実機条件を再現できない。
			_device->BeginFrame();
			scene.Update(meshes); // 実機同様: 毎フレーム再構築(GPU in-flight 中の Upload 上書き)
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			// X ミラー = 実カメラ(RH)と同じスクリーン巻き方向(back cull で表面が残る向き)。
			const Matrix44f stressViewProj{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ -1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 64, 64, scene, outputs, stressViewProj) };
			const GBufferOutput gbuffer{ resolve.AddPass(graph, 64, 64, scene, outputs, vis,
				stressViewProj, view.cameraPos, MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };

			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"StressReadback", pixelReadback,
				rhi::BufferDesc{ .sizeInBytes = kFrames * kFrameBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct StressCopyPassData
			{
				RGTextureSRV baseColor{};
			};
			graph.AddComputePass<StressCopyPassData>(u8"StressPixelCopy",
				[&](ComputePassBuilder& builder, StressCopyPassData& data)
				{
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[pixelReadback, texture = gbuffer.baseColor, frame](
					const RenderGraphRegistry& registry, const StressCopyPassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(pixelReadback, frame * kFrameBytes, registry.GetTexture(texture), 0, 0);
				});

			graph.Compile();
			lastSync = graph.Execute(); // CPU 待ちなし=フレーム重なりを再現
			_device->EndFrame();
		}
		_device->WaitCpu(lastSync);
		_device->WaitIdle();

		// 全フレームの中心画素が安定して赤(欠けたフレーム=ちらつきの再現)。
		const uint8_t* pixels{ static_cast<const uint8_t*>(_device->GetMappedAddress(pixelReadback)) };
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			const uint8_t* center{ pixels + frame * kFrameBytes + 32 * 256 + 32 * 4 };
			EXPECT_EQ(center[2], 255u) << "frame " << frame << " の中心画素が欠けた(ちらつき再現)";
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(pixelReadback);
		_device->DestroyBuffer(materialParams);
	}

	TEST(MeshletVisBufferRace, DynamicSceneUploadIsFrameCoherent)
	{
		// 毎フレーム「内容が変わる」シーンのフレーム整合: インスタンスを周期 3 でフラスタム内外へ
		// 動かし、各フレームのカリング結果がそのフレームの CPU 入力と一致することを検証する。
		// 単一 Upload バッファへの上書き(GPU in-flight 読み取りとの競合)があると、実行中の旧フレームが
		// 新フレームのレコードを読んで結果がズレる(=ちらつきの機序)。
		//
		// 意図的に validation なしの単独デバイスで走らせる: GPU-based validation はコマンドリスト
		// 実行を直列化するため CPU/GPU の重なり(レースの窓)自体が開かず、偽陰性になる。
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ShaderLibrary shaders{};
		auto uploads{ std::make_unique<GpuUploadManager>(*device) };
		auto pool{ std::make_unique<RenderGraphResourcePool>(*device) };
		auto materialShaders{ std::make_unique<MaterialShaderCache>(*device, shaders) };
		auto psoCache{ std::make_unique<PsoCache>(*device) };

		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		StaticMeshRenderResource resource{
			StaticMeshRenderResource::Create(*device, *uploads, meshData, u8"VisBufferDynamicQuad") };
		uploads->Flush();

		MeshMaterialBinding binding{};
		binding.pipeline = materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
		binding.resolvePipeline = materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
		binding.paramOffset = 0;
		binding.rtDefaultMaterialLayout = true;

		MeshFeature meshes{ *device };
		const MeshHandle handle{ meshes.AcquireMesh(resource, { binding }, Matrix44f::Identity) };

		MeshletCullPass cull{ *device, shaders, *psoCache };
		MeshletScene scene{ *device };
		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f; // 法線ゼロ+d=1 = 常時可視
		}
		// 平面 0 だけ実平面(+Z 向き・d=-1): 恒等位置(中心 z=0.5, r≈0.71)は可視、z-10 へ動かすと不可視。
		view.frustumPlanes[0][0] = 0.0f;
		view.frustumPlanes[0][1] = 0.0f;
		view.frustumPlanes[0][2] = 1.0f;
		view.frustumPlanes[0][3] = -1.0f;
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		constexpr uint32_t kFrames{ 32 };
		constexpr uint32_t kSlotBytes{ 16 };
		const rhi::BufferHandle readback{ device->CreateBuffer({ .sizeInBytes = kFrames * kSlotBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"DynamicCullReadback" }) };

		// GPU バラスト: 毎フレーム数十 ms の大容量コピーをカリングの前に積み、GPU 実行が CPU の
		// 次フレーム更新より確実に遅れる(=in-flight 重なりが実機同様に開く)状況を作る。
		// これが無いと GPU が即実行を終えてレースの窓が開かず、上書きバグを検出できない。
		constexpr uint64_t kBallastBytes{ 256ull * 1024 * 1024 };
		const rhi::BufferHandle ballastSrc{ device->CreateBuffer({ .sizeInBytes = kBallastBytes,
			.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"DynamicBallastSrc" }) };
		const rhi::BufferHandle ballastDst{ device->CreateBuffer({ .sizeInBytes = kBallastBytes,
			.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"DynamicBallastDst" }) };

		const Matrix44f outsideTransform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -10.0f }) };

		rhi::SyncPoint lastSync{};
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			device->BeginFrame();
			// 周期 3 で可視/不可視を切り替える(周期 2 だと in-flight 深さ 2 と同位相になり、
			// GPU が 2 フレーム後のデータを読む破れが「同内容」で偽陰性になる)。
			meshes.SetTransform(handle, (frame % 3 == 0) ? Matrix44f::Identity : outsideTransform);
			scene.Update(meshes);
			RenderGraph graph{ *device, *pool };

			// バラスト(カリングより先に実行される)。graph 外の import 依存は不要 = 生のコピーを直接記録。
			const RGBufferHandle ballastHandle{ graph.ImportBuffer(u8"DynamicBallast", ballastDst,
				rhi::BufferDesc{ .sizeInBytes = kBallastBytes,
					.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct BallastPassData
			{
			};
			graph.AddComputePass<BallastPassData>(u8"DynamicBallastCopy",
				[&](ComputePassBuilder& builder, BallastPassData&)
				{
					(void)builder.Write(ballastHandle, rhi::PipelineAccess::CopyDst);
				},
				[ballastSrc, ballastDst](const RenderGraphRegistry&, const BallastPassData&, rhi::CommandContext& ctx)
				{
					for (int i = 0; i < 24; ++i)
					{
						ctx.CopyBuffer(ballastDst, 0, ballastSrc, 0, kBallastBytes);
					}
				});

			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };

			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"DynamicCullReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kFrames * kSlotBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct DynamicCopyPassData
			{
				RGBufferReadAccess counters{};
				RGBufferReadAccess drawArgs{};
			};
			graph.AddComputePass<DynamicCopyPassData>(u8"DynamicCullCopy",
				[&](ComputePassBuilder& builder, DynamicCopyPassData& data)
				{
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					// drawArgs も読んで MeshletCull 本体の culling を防ぐ。
					data.drawArgs = builder.Read(outputs.meshDispatchArgs, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, frame](const RenderGraphRegistry& registry, const DynamicCopyPassData& data,
					rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, frame * kSlotBytes, registry.GetBuffer(data.counters), 0, kSlotBytes);
				});

			graph.Compile();
			lastSync = graph.Execute(); // CPU 待ちなし
			device->EndFrame();
		}
		device->WaitCpu(lastSync);
		device->WaitIdle();

		const auto* counts{ static_cast<const uint32_t*>(device->GetMappedAddress(readback)) };
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			const uint32_t expected{ (frame % 3 == 0) ? 1u : 0u };
			EXPECT_EQ(counts[frame * 4 + 0], expected) << "frame " << frame << ": 可視インスタンス数が入力と不整合";
			EXPECT_EQ(counts[frame * 4 + 1], expected) << "frame " << frame << ": 可視メッシュレット数が入力と不整合";
		}

		meshes.ReleaseMesh(handle);
		device->DestroyBuffer(readback);
		device->DestroyBuffer(ballastSrc);
		device->DestroyBuffer(ballastDst);
		materialShaders.reset(); // device 破棄より前に PSO を返す
		resource.Destroy(*device);
		pool.reset();
		uploads.reset();
		device->WaitIdle();
	}

	TEST_F(MeshletVisBufferTest, CookedSceneCullCountsAreFrameStable)
	{
		// エディタ実機の再現(実データ版): cook 済み Sponza 全メッシュ+実フラスタム+LOD 選択有効で
		// フレームループ(Begin/EndFrame・CPU 待ちなし)を回し、静的入力に対して可視カウントが
		// 全フレーム同一であることを検証する(揺れ=ちらつきの再現)。
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() }; // exe 相対(CWD 非依存)
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}

		std::vector<StaticMeshRenderResource> resources{};
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() != L".znasset")
			{
				continue;
			}
			RenderMeshData meshData{};
			if (!ReadMeshAssetFile(entry.path().u8string().c_str(), meshData) || meshData.meshletLods.empty())
			{
				continue;
			}
			resources.push_back(StaticMeshRenderResource::Create(
				*_device, *_uploads, meshData, u8"CookedAuditMesh"));
		}
		if (resources.empty())
		{
			GTEST_SKIP() << "meshlet 付き cooked メッシュなし";
		}
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshMaterialBinding binding{ MakeDefaultBinding() };
		std::vector<MeshHandle> handles{};
		for (StaticMeshRenderResource& resource : resources)
		{
			handles.push_back(meshes.AcquireMesh(resource, { binding }, Matrix44f::Identity));
		}

		// 実カメラ(Sponza の内側あたりから見回す想定の固定視点)+実フラスタム+LOD 有効。
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(0.7f), Vector3f{ 2.0f, 3.0f, -6.0f }) };
		const Matrix44f worldToView{ cameraToWorld.InverseFast() };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		const Matrix44f viewProj{ viewToClip * worldToView };

		MeshletCullViewParams view{};
		BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
		view.cameraPos = CameraPositionFromWorldToView(worldToView);
		view.viewForward = CameraForwardFromWorldToView(worldToView);
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		view.lodScale = 0.5f * 1080.0f * m[5];
		view.lodPixelThreshold = 1.0f; // エディタ既定と同じ(LOD 選択を有効化)

		constexpr uint32_t kFrames{ 32 };
		const rhi::BufferHandle countReadback{ _device->CreateBuffer({ .sizeInBytes = kFrames * 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"CookedCullCounts" }) };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		VisBufferPass visBuffer{ *_device, *_shaders, *_psoCache };
		VisBufferResolvePass resolve{ *_device, *_shaders, *_psoCache };
		const rhi::BufferHandle materialParams{ _device->CreateBuffer({ .sizeInBytes = sizeof(GpuMaterial),
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"CookedMaterial" }) };
		const GpuMaterial defaultMaterial{};
		std::memcpy(_device->GetMappedAddress(materialParams), &defaultMaterial, sizeof(defaultMaterial));

		MeshletScene scene{ *_device };
		rhi::SyncPoint lastSync{};
		for (uint32_t frame = 0; frame < kFrames; ++frame)
		{
			_device->BeginFrame();
			scene.Update(meshes);
			RenderGraph graph{ *_device, *_pool };
			const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
			const VisBufferOutput vis{ visBuffer.AddPass(graph, 256, 144, scene, outputs, viewProj) };

			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CookedCullCounts", countReadback,
				rhi::BufferDesc{ .sizeInBytes = kFrames * 16, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CountCopyPassData
			{
				RGBufferReadAccess counters{};
				RGTextureSRV baseColor{};
			};
			// baseColor を読んでラスタ/リゾルブを未消費カリングから守りつつ、counters を frame 別へ。
			const GBufferOutput gbuffer{ resolve.AddPass(graph, 256, 144, scene, outputs, vis,
				viewProj, view.cameraPos, MaterialBufferRef{ .srvIndex = _device->GetSrvIndex(materialParams) }) };
			graph.AddComputePass<CountCopyPassData>(u8"CookedCountCopy",
				[&](ComputePassBuilder& builder, CountCopyPassData& data)
				{
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[countReadback, frame](
					const RenderGraphRegistry& registry, const CountCopyPassData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(countReadback, frame * 16, registry.GetBuffer(data.counters), 0, 16);
				});

			graph.Compile();
			lastSync = graph.Execute();
			_device->EndFrame();
		}
		_device->WaitCpu(lastSync);
		_device->WaitIdle();

		const uint32_t* counts{ static_cast<const uint32_t*>(_device->GetMappedAddress(countReadback)) };
		std::printf("[cooked] frame0: visibleInstances=%u visibleMeshlets=%u\n", counts[0], counts[1]);
		EXPECT_GT(counts[0], 0u);
		EXPECT_GT(counts[1], 0u);
		for (uint32_t frame = 1; frame < kFrames; ++frame)
		{
			EXPECT_EQ(counts[frame * 4 + 0], counts[0]) << "frame " << frame << ": 可視インスタンス数が揺れた";
			EXPECT_EQ(counts[frame * 4 + 1], counts[1]) << "frame " << frame << ": 可視メッシュレット数が揺れた";
		}

		for (const MeshHandle handle : handles)
		{
			meshes.ReleaseMesh(handle);
		}
		_device->DestroyBuffer(materialParams);
		_device->DestroyBuffer(countReadback);
		for (StaticMeshRenderResource& resource : resources)
		{
			resource.Destroy(*_device);
		}
	}

	TEST_F(MeshletVisBufferTest, FrustumRejectsInstanceOutsidePlanes)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"VisBufferTestQuad2");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);

		// 拒否平面 1 枚(法線 +Z・w=-100 → z<100-r で不可視 … クアッドは z=0.5 なので dot+w = -99.5 < -r)。
		MeshletCullViewParams view{};
		for (float(&plane)[4] : view.frustumPlanes)
		{
			plane[3] = 1.0f;
		}
		view.frustumPlanes[0][2] = 1.0f;
		view.frustumPlanes[0][3] = -100.0f;
		view.cameraPos = Vector3f{ 0.0f, 0.0f, -2.0f };
		view.viewForward = Vector3f{ 0.0f, 0.0f, 1.0f };

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"MeshletCullReadback2" }) };

		MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };

		struct ReadbackPassData
		{
			RGBufferReadAccess counters{};
		};
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CullReadback2", readback,
			rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		graph.AddComputePass<ReadbackPassData>(u8"CullReadbackCopy2",
			[&](ComputePassBuilder& builder, ReadbackPassData& data)
			{
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const ReadbackPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.counters), 0, 16);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		uint32_t counters[4]{};
		std::memcpy(counters, _device->GetMappedAddress(readback), sizeof(counters));
		EXPECT_EQ(counters[0], 0u) << "フラスタム外のインスタンスはカリングされる";
		EXPECT_EQ(counters[1], 0u);

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(readback);
	}

	// 真 SDSM: GPU フィット CS(CsShadowCascadeFit)が CPU 実装(FitCascades)と一致することを実 GPU で
	// 検証する。合成 min/max 深度を注入してフィットバッファをリードバックし、CPU 側で同じ可視レンジ規則
	// (reverse-Z 線形化 → ×1.2 量子化 → ガードカスケード)を再現した FitCascades の出力と比較する
	// (シェーダ移植の等価性はこのテストが凍結。両実装を変えるときは必ず対で)。
	TEST_F(MeshletVisBufferTest, GpuCascadeFitMatchesCpuFit)
	{
		// 入力は ×1.2 量子化の境界から離れた値を選ぶ(log/exp の CPU/GPU 誤差で floor/ceil が割れると
		// レンジが 1 段ずれて比較にならない。実行時は毎フレーム同一実装が書くので境界問題は無い)。
		constexpr float kNear{ 0.1f };
		constexpr float kMinDepth{ 0.02f }; // 可視最遠 = near/minDepth = 5.0
		constexpr float kMaxDepth{ 0.5f };  // 可視最近 = near/maxDepth = 0.2
		constexpr float kFarPlane{ 60.0f }; // シャドウ距離(ガードカスケードが立つ)

		CascadeFitParams fitParams{};
		fitParams.cameraPosition = Vector3f{ 1.0f, 2.0f, -3.0f };
		fitParams.cameraForward = Vector3f{ 0.0f, 0.0f, 1.0f };
		fitParams.cameraRight = Vector3f{ 1.0f, 0.0f, 0.0f };
		fitParams.cameraUp = Vector3f{ 0.0f, 1.0f, 0.0f };
		fitParams.tanHalfFovX = 0.6f;
		fitParams.tanHalfFovY = 0.45f;
		fitParams.nearPlane = kNear;
		{
			// GPU 定数は正規化済みライト方向が契約(AddGpuFitPasses と同じ)。CPU 側へも同じ値を渡す。
			const float x{ 0.3f }, y{ -0.8f }, z{ 0.2f };
			const float len{ std::sqrt(x * x + y * y + z * z) };
			fitParams.lightDirection = Vector3f{ x / len, y / len, z / len };
		}
		const ShadowCascadeFitSettings settings{ .resolution = 2048, .splitLambda = 0.8f, .casterMargin = 30.0f };

		// ---- CPU リファレンス(シェーダの可視レンジ規則を再現。初回 = ヒステリシス無し)。 ----
		float visibleMin{ kNear / kMaxDepth };
		float visibleMax{ kNear / kMinDepth };
		const float quantStep{ std::log(1.2f) };
		visibleMin = std::exp(std::floor(std::log(std::fmax(visibleMin, kNear)) / quantStep) * quantStep);
		visibleMax = std::exp(std::ceil(std::log(std::fmax(visibleMax, visibleMin)) / quantStep) * quantStep);
		const float rangeNear{ std::fmax(visibleMin, kNear) };
		const float rangeFar{ std::fmin(std::fmax(visibleMax, rangeNear * 1.5f), kFarPlane) };
		ASSERT_LT(rangeNear, rangeFar);
		const CascadeFitOutput cpu{ FitCascades(fitParams, settings, rangeNear, rangeFar, kFarPlane) };
		ASSERT_EQ(cpu.count, 4u);

		// ---- GPU: 合成 minMax(Upload SRV 直参照)+ フィットバッファでフィット CS を 1 発。 ----
		const rhi::BufferHandle minMax{ _device->CreateBuffer({ .sizeInBytes = 8,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload,
			.debugName = u8"FitTestMinMax" }) };
		{
			float depths[2]{ kMinDepth, kMaxDepth };
			std::memcpy(_device->GetMappedAddress(minMax), depths, sizeof(depths));
		}
		constexpr uint64_t kFitBytes{ 256ull * 4 + 16 };
		const rhi::BufferHandle fitBuffer{ _device->CreateBuffer({ .sizeInBytes = kFitBytes,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"FitTestBuffer" }) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kFitBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"FitTestReadback" }) };

		rhi::ComputePipelineDesc fitDesc{};
		fitDesc.computeShader = _shaders->GetBytecode("Passes.ShadowCascadeFit", "CsShadowCascadeFit");
		fitDesc.debugName = u8"FitTestPipeline";
		const rhi::PipelineHandle fitPipeline{ _psoCache->GetOrCreate(fitDesc) };

		RenderGraph graph{ *_device, *_pool };
		const RGBufferHandle rgFit{ graph.ImportBuffer(u8"FitTestBuffer", fitBuffer,
			_device->GetBufferDesc(fitBuffer), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopySrc) };
		struct FitPassData
		{
			RGBufferWriteAccess fit{};
		};
		graph.AddComputePass<FitPassData>(u8"FitTestDispatch",
			[&](ComputePassBuilder& builder, FitPassData& data)
			{
				data.fit = builder.Write(rgFit, rhi::PipelineAccess::UavCompute);
			},
			[device = _device.get(), fitPipeline, fitParams, settings, minMaxSrv = _device->GetSrvIndex(minMax)](
				const RenderGraphRegistry& registry, const FitPassData& data, rhi::CommandContext& ctx)
			{
				generated::targets::windows_dx12::gCascadeFitCB constants{};
				constants.cameraPosition = fitParams.cameraPosition;
				constants.nearPlane = fitParams.nearPlane;
				constants.cameraForward = fitParams.cameraForward;
				constants.tanHalfFovX = fitParams.tanHalfFovX;
				constants.cameraRight = fitParams.cameraRight;
				constants.tanHalfFovY = fitParams.tanHalfFovY;
				constants.cameraUp = fitParams.cameraUp;
				constants.farPlane = kFarPlane;
				constants.lightDirection = fitParams.lightDirection;
				constants.splitLambda = settings.splitLambda;
				constants.casterMargin = settings.casterMargin;
				constants.resolution = static_cast<float>(settings.resolution);
				constants.minMaxSrv = minMaxSrv;
				constants.fitUav = registry.GetUavIndex(data.fit);
				constants.resetHistory = 1u; // バッファ生成直後 = 状態は未定義
				ctx.SetPipeline(fitPipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});
		struct FitCopyPassData
		{
			RGBufferReadAccess fit{};
		};
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FitTestReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kFitBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		graph.AddComputePass<FitCopyPassData>(u8"FitTestCopy",
			[&](ComputePassBuilder& builder, FitCopyPassData& data)
			{
				data.fit = builder.Read(rgFit, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback](const RenderGraphRegistry& registry, const FitCopyPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.fit), 0, kFitBytes);
			});

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		// ---- 比較(行列 16 要素・texel・split・平面)。log/exp と dot の縮約順で最終ビットは揃わないため
		//      相対 1% + 絶対 2e-3 の許容(桁が合っていれば移植ミスは検出できる粒度)。 ----
		const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		for (uint32_t cascade{ 0 }; cascade < cpu.count; ++cascade)
		{
			const uint8_t* block{ mapped + cascade * 256 };
			float gpuMatrix[16];
			std::memcpy(gpuMatrix, block, sizeof(gpuMatrix));
			float cpuMatrix[16];
			std::memcpy(cpuMatrix, &cpu.viewProj[cascade], sizeof(cpuMatrix));
			for (int i{ 0 }; i < 16; ++i)
			{
				const float tolerance{ std::fmax(2e-3f, std::fabs(cpuMatrix[i]) * 0.01f) };
				EXPECT_NEAR(gpuMatrix[i], cpuMatrix[i], tolerance)
					<< "cascade " << cascade << " viewProj[" << i << "]";
			}
			float gpuTexel{}, gpuSplit{}, gpuLodScale{};
			std::memcpy(&gpuTexel, block + 64, 4);
			std::memcpy(&gpuSplit, block + 68, 4);
			std::memcpy(&gpuLodScale, block + 72, 4);
			EXPECT_NEAR(gpuTexel, cpu.texelWorldSize[cascade], cpu.texelWorldSize[cascade] * 0.01f)
				<< "cascade " << cascade << " texelWorldSize";
			EXPECT_NEAR(gpuSplit, cpu.splits[cascade], std::fmax(2e-3f, cpu.splits[cascade] * 0.01f))
				<< "cascade " << cascade << " split";
			EXPECT_NEAR(gpuLodScale * gpuTexel, 1.0f, 1e-3f) << "lodScale = 1/texel";
			// +76 = スライス near(cascade 0 = rangeNear、以降は前段の far)。ディザ帯域の基準。
			float gpuSplitNear{};
			std::memcpy(&gpuSplitNear, block + 76, 4);
			const float cpuSplitNear{ cascade == 0 ? cpu.rangeNear : cpu.splits[cascade - 1] };
			EXPECT_NEAR(gpuSplitNear, cpuSplitNear, std::fmax(2e-3f, cpuSplitNear * 0.01f))
				<< "cascade " << cascade << " splitNear";

			// 平面: near(index 4)は常時通過(パンケーキング契約)、far(index 5)の法線 = -lightForward。
			float planes[6][4];
			std::memcpy(planes, block + 80, sizeof(planes));
			EXPECT_GT(planes[4][3], 1.0e29f) << "cascade " << cascade << " near 平面は常時通過";
			EXPECT_NEAR(planes[5][0], -fitParams.lightDirection.GetX(), 1e-4f);
			EXPECT_NEAR(planes[5][1], -fitParams.lightDirection.GetY(), 1e-4f);
			EXPECT_NEAR(planes[5][2], -fitParams.lightDirection.GetZ(), 1e-4f);
		}
		// ガードカスケード: 最終 split = シャドウ距離(レンジ急変の受光面を必ず受け止める)。
		float lastSplit{};
		std::memcpy(&lastSplit, mapped + (cpu.count - 1) * 256 + 68, 4);
		EXPECT_NEAR(lastSplit, kFarPlane, kFarPlane * 0.01f);
		// ヒステリシス状態: 初回書き込み(valid=1・生の可視レンジ)。
		float stateMin{}, stateMax{};
		uint32_t stateValid{};
		std::memcpy(&stateMin, mapped + 1024, 4);
		std::memcpy(&stateMax, mapped + 1028, 4);
		std::memcpy(&stateValid, mapped + 1032, 4);
		EXPECT_EQ(stateValid, 1u);
		EXPECT_NEAR(stateMin, kNear / kMaxDepth, 1e-4f);
		EXPECT_NEAR(stateMax, kNear / kMinDepth, 1e-3f);

		_device->DestroyBuffer(readback);
		_device->DestroyBuffer(fitBuffer);
		_device->DestroyBuffer(minMax);
	}

	// 真 SDSM の一気通貫: CascadedShadowRenderer::AddPasses(GPU フィットモード)を full validation 下で
	// 2 フレーム実行する(リダクション → フィット CS → meshlet カリング(フィット読み)→ シャドウ深度
	// (レガシー b1 = フィットバッファ root CBV・新設 CbvGraphics バリア込み)→ フィットバッファ検証)。
	// 2 フレーム目は永続バッファの steady-access 再 import 経路を踏む。
	TEST_F(MeshletVisBufferTest, GpuFitShadowPassesExecuteEndToEnd)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"GpuFitShadowQuad");
		_uploads->Flush();

		MeshFeature meshes{ *_device };
		const MeshHandle handle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };

		MeshletCullPass cullPass{ *_device, *_shaders, *_psoCache };
		MeshletShadowPass shadowPass{ *_device, *_shaders, *_psoCache };
		CascadedShadowRenderer shadowRenderer{ *_device, *_shaders, *_psoCache };
		shadowRenderer.Settings().resolution = 64; // テストは小マップで十分(既定 2048 は readback が重い)

		MeshletShadowContext meshletContext{};
		meshletContext.cullPass = &cullPass;
		meshletContext.shadowPass = &shadowPass;
		meshletContext.scene = &scene;
		meshletContext.lodPixelThreshold = 0.0f; // LOD0 固定(実機既定と同じ)

		constexpr uint32_t kWidth{ 64 };
		constexpr uint32_t kHeight{ 64 };
		constexpr uint64_t kFitBytes{ 256ull * 4 + 16 };
		const rhi::BufferHandle fitReadback{ _device->CreateBuffer({ .sizeInBytes = kFitBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"GpuFitReadback" }) };
		constexpr uint32_t kMapBytes{ 64 * 256 }; // 64 行 × rowPitch 256B(D32)
		const rhi::BufferHandle mapReadback{ _device->CreateBuffer({ .sizeInBytes = 4ull * kMapBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"GpuFitMapReadback" }) };

		rhi::SyncPoint lastSync{};
		for (uint32_t frame{ 0 }; frame < 2; ++frame)
		{
			_device->BeginFrame();
			scene.Update(meshes);
			ASSERT_GT(scene.VisibleMeshletCapacity(), 0u);

			RenderView view{};
			view.SetDimensions(kWidth, kHeight);
			view.SetViewTransforms(Matrix44f::Identity,
				Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f));
			view.SetNearPlane(0.1f);
			view.SetFrameIndex(frame);

			RenderGraph graph{ *_device, *_pool };
			scene.FlushUploads(graph);

			// シーン深度(reverse-Z クリアのみ = ジオメトリ無し → フィットは全レンジ)。
			rhi::TextureDesc sceneDepthDesc{};
			sceneDepthDesc.width = kWidth;
			sceneDepthDesc.height = kHeight;
			sceneDepthDesc.format = rhi::TextureFormat::D32_Float;
			sceneDepthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			sceneDepthDesc.clearDepth = 0.0f;
			const RGTextureHandle sceneDepth{ graph.CreateTexture(u8"GpuFitSceneDepth", sceneDepthDesc) };
			struct DepthClearData
			{
				RGTextureHandle depth{};
			};
			graph.AddRasterPass<DepthClearData>(u8"GpuFitSceneDepthClear",
				[&](RasterPassBuilder& builder, DepthClearData& data)
				{
					data.depth = builder.UseDepthTarget(graph.CreateDSV(sceneDepth),
						rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				},
				[](const RenderGraphRegistry&, const DepthClearData&, rhi::CommandContext&) {});

			const ShadowOutput output{ shadowRenderer.AddPasses(graph, view,
				Vector3f{ 0.3f, -0.8f, 0.2f }, Span<const DrawPacket>{}, &meshletContext, sceneDepth) };
			ASSERT_TRUE(output.gpuFit);
			ASSERT_EQ(output.count, 4u);
			ASSERT_TRUE(output.fitBuffer.IsValid());

			// 全カスケードとフィットバッファを readback(読み手が居ることでパス culling も防ぐ)。
			const RGBufferHandle fitHandle{ graph.ImportBuffer(u8"GpuFitReadback", fitReadback,
				rhi::BufferDesc{ .sizeInBytes = kFitBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			const RGBufferHandle mapHandle{ graph.ImportBuffer(u8"GpuFitMapReadback", mapReadback,
				rhi::BufferDesc{ .sizeInBytes = 4ull * kMapBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct FitEndToEndCopyData
			{
				RGBufferReadAccess fit{};
				RGTextureSRV maps[4]{};
			};
			graph.AddComputePass<FitEndToEndCopyData>(u8"GpuFitEndToEndCopy",
				[&](ComputePassBuilder& builder, FitEndToEndCopyData& data)
				{
					data.fit = builder.Read(output.fitBuffer, rhi::PipelineAccess::CopySrc);
					for (uint32_t i{ 0 }; i < 4; ++i)
					{
						data.maps[i] = builder.Read(graph.CreateSRV(output.maps[i]), rhi::PipelineAccess::CopySrc);
					}
					// readback への Write 宣言 = このコピーがパス culling されないための root。
					(void)builder.Write(fitHandle, rhi::PipelineAccess::CopyDst);
					(void)builder.Write(mapHandle, rhi::PipelineAccess::CopyDst);
				},
				[fitReadback, mapReadback, maps = std::array<RGTextureHandle, 4>{
					output.maps[0], output.maps[1], output.maps[2], output.maps[3] }](
					const RenderGraphRegistry& registry, const FitEndToEndCopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(fitReadback, 0, registry.GetBuffer(data.fit), 0, kFitBytes);
					for (uint32_t i{ 0 }; i < 4; ++i)
					{
						ctx.CopyTextureToBuffer(mapReadback, i * kMapBytes, registry.GetTexture(maps[i]), 0, 0);
					}
				});

			graph.Compile();
			lastSync = graph.Execute();
			_device->EndFrame();
		}
		_device->WaitCpu(lastSync);
		_device->WaitIdle();

		// フィットバッファ: ジオメトリ無し = 全レンジ [near, distance] を 4 分割(ガード不活性)。
		// 最終カスケードの split = シャドウ距離。行列対角(スケール 1/radius)が非ゼロ = CS が実書込した証。
		const uint8_t* fit{ static_cast<const uint8_t*>(_device->GetMappedAddress(fitReadback)) };
		float lastSplit{};
		std::memcpy(&lastSplit, fit + 3 * 256 + 68, 4);
		EXPECT_NEAR(lastSplit, shadowRenderer.Settings().distance, shadowRenderer.Settings().distance * 0.01f);
		for (uint32_t cascade{ 0 }; cascade < 4; ++cascade)
		{
			float m00{};
			std::memcpy(&m00, fit + cascade * 256, 4);
			EXPECT_NE(m00, 0.0f) << "cascade " << cascade << " のフィット行列が未書込";
		}
		// シャドウマップ: クアッド(唯一のキャスター)がどこかのカスケードに落ちている = 深度 < 1 の
		// テクセルが存在する(meshlet 経路の描画と b1 = フィット CBV の double-check)。
		const uint8_t* mapBytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(mapReadback)) };
		uint32_t written{ 0 };
		for (uint32_t i{ 0 }; i < 4; ++i)
		{
			for (uint32_t y{ 0 }; y < 64; ++y)
			{
				const float* row{ reinterpret_cast<const float*>(mapBytes + i * kMapBytes + y * 256) };
				for (uint32_t x{ 0 }; x < 64; ++x)
				{
					written += row[x] < 1.0f ? 1u : 0u;
				}
			}
		}
		EXPECT_GT(written, 0u) << "キャスターがどのカスケードにも描かれていない(フィット行列 or b1 経路の破れ)";

		meshes.ReleaseMesh(handle);
		_device->DestroyBuffer(mapReadback);
		_device->DestroyBuffer(fitReadback);
	}
}
