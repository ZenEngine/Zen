#include "GBufferNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "SkyNode.h"

#include "../../Common/HzbPass.h"
#include "../../GBuffer/GBufferPass.h"
#include "../../VisBuffer/MeshletCullPass.h"
#include "../../VisBuffer/MeshletScene.h"
#include "../../VisBuffer/VisBufferPass.h"
#include "../../VisBuffer/VisBufferSwRasterPass.h"
#include "../../VisBuffer/VisBufferResolvePass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogVisBuffer, Info, All);

	void GBufferNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeGBuffer, 0)
			.Requires<DrawListsProduct>().Produces<GBufferProduct>().Produces<MeshletCullProduct>();
	}

	GBufferNode::GBufferNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_hzbPass = std::make_unique<HzbPass>(context.device, context.shaders, context.psoCache);
		_meshletCullPass = std::make_unique<MeshletCullPass>(context.device, context.shaders, context.psoCache);
		_visBufferPass = std::make_unique<VisBufferPass>(context.device, context.shaders, context.psoCache);
		if (context.device.SupportsInt64Atomics())
		{
			_visBufferSwRasterPass = std::make_unique<VisBufferSwRasterPass>(context.device, context.shaders, context.psoCache);
		}
		_visBufferResolvePass = std::make_unique<VisBufferResolvePass>(context.device, context.shaders, context.psoCache);
	}

	GBufferNode::~GBufferNode()
	{

	}

	void GBufferNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		GBufferProduct::Type gbufferProduct{};
		MeshletCullProduct::Type meshletCullProduct{};

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const uint32_t width{ ctx.width };
		const uint32_t height{ ctx.height };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const bool visBufferEnabled{ drawLists.visBufferEnabled };
		const Span<const DrawPacket> gbufferPackets{ drawLists.gbuffer };

		// ---- G-Buffer 生成: VisBuffer 経路(カリング → ラスタ → リゾルブ → レガシー残を Load 合成)か、
		//      従来の直描き。どちらも出力契約は GBufferOutput(下流は無変更)。 ----
		GBufferOutput& gbuffer{ gbufferProduct.textures };
		bool& gbufferFromVisBuffer{ gbufferProduct.fromVisBuffer };
		RGTextureHandle& visBufferTexture{ gbufferProduct.visBufferTexture };  // Meshlet 可視化(ViewMode::Meshlet)用。VisBuffer 経路でだけ有効になる
		MeshletCullOutputs& meshletCull{ meshletCullProduct.cull };    // 同上(S2H で counters/args/可視リストの実値を画面へ出す)
		MeshletVelocityDraw& meshletVelocityDraw{ meshletCullProduct.velocityDraw }; // メッシュレット経路の velocity(MS 再ラスタ)。capacity 0 = 無効
		RGTextureHandle& phase1HzbTexture{ gbufferProduct.phase1HzbTexture };  // 二相化の相1 Hi-Z(hzb1)。Hi-Z 可視化(ViewMode::Hzb)でこれを表示して中身を検証する
		uint32_t& phase1HzbMips{ gbufferProduct.phase1HzbMips };
		if (visBufferEnabled)
		{
			// meshletScene->Update は collect 前(シャドウの meshlet カリング対応)に済んでいる。
			// capacity 0(インスタンスは登録済みだが meshlet 予約が未着=ロード過渡)だと
			// MeshletCullPass::AddPasses が空アウトプット(全ハンドル無効)を返し、無効ハンドルで
			// rasterize してしまう。その間はレガシー直描き(下の !gbufferFromVisBuffer)へ落とす。
			if (meshletScene->InstanceCount() > 0 && meshletScene->VisibleMeshletCapacity() > 0)
			{
				// カリング/LOD 選択は **unjittered** 行列で行う(TAA のサブピクセルジッタを可視判定に
				// 入れない=境界メッシュレットの出入り・LOD 段のフレーム毎フリップを防ぐ)。
				// ラスタ/リゾルブは従来通りジッタ入り view.ViewProj()(描画・深度復元との整合)。
				Matrix44f unjitteredClip{ view.ViewToClip() };
				{
					float m[16];
					std::memcpy(m, &unjitteredClip, sizeof(m));
					// 注入側(ViewportRenderer)の逆操作。注入列は投影で異なる:
					// 透視(m[11]=-1)= 列 2 減算 / 正射影(m[11]=0)= 列 3(平行移動)加算。
					if (m[11] != 0.0f)
					{
						m[8] += view.JitterX();
						m[9] += view.JitterY();
					}
					else
					{
						m[12] -= view.JitterX();
						m[13] -= view.JitterY();
					}
					std::memcpy(&unjitteredClip, m, sizeof(m));
				}
				const Matrix44f unjitteredViewProj{ unjitteredClip * view.WorldToView() };

				MeshletCullViewParams cullView{};
				BuildMeshletFrustumPlanes(unjitteredViewProj, cullView.frustumPlanes);
				cullView.cameraPos = CameraPositionFromWorldToView(view.WorldToView());
				// 投影誤差換算: 誤差[world] × (0.5·画面高·projScaleY) / 距離 = 誤差[px]。
				// 正射影(m[11]=0)は距離不変で 0.5·画面高/halfHeight = px/world がそのまま係数(orthoLod)。
				float viewToClip[16];
				std::memcpy(viewToClip, &unjitteredClip, sizeof(viewToClip));
				cullView.lodScale = 0.5f * static_cast<float>(height) * viewToClip[5]; // m11(カラムメジャー)
				cullView.orthoLod = viewToClip[11] == 0.0f;
				cullView.viewForward = CameraForwardFromWorldToView(view.WorldToView());
				cullView.lodPixelThreshold = GCVarVisBufferLodError.Get();
				cullView.occlusionMinHzbTexels = static_cast<uint32_t>((std::max)(1, GCVarVisBufferOcclusionMinTexels.Get()));
				cullView.clusterLodEnabled = GCVarVisBufferClusterLod.Get() != 0;

				// GPU オクルージョン用の Hi-Z 履歴(前フレーム Hi-Z を今フレームのカリングで引く)。cur は
				// ラスタ後に必ず書くので、書く前提が立つ(capacity>0)フレームだけ Import する。
				RGTextureHandle hzbCur{};
				uint16_t hzbLevels{ 0 };
				if (meshletScene->VisibleMeshletCapacity() > 0 && GCVarVisBufferOcclusion.Get() != 0)
				{
					HistoryTexture& hzbHistory{ ctx.state.visBufferHzbHistory }; // view 状態(ViewportId 対応)が所有
					const uint32_t hzbW{ HzbPass::HalfDimension(width) };
					const uint32_t hzbH{ HzbPass::HalfDimension(height) };
					hzbLevels = HzbPass::ComputeLevelCount(width, height);
					rhi::TextureDesc hzbDesc{};
					hzbDesc.width = hzbW;
					hzbDesc.height = hzbH;
					hzbDesc.format = rhi::TextureFormat::R32_Float;
					hzbDesc.numMipLevels = static_cast<uint8_t>(hzbLevels);
					hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
					const HistoryTextureHandles hzbHist{ hzbHistory.Import(graph, hzbDesc, view.FrameIndex()) };
					hzbCur = hzbHist.cur;
					cullView.prevViewProj = view.PrevViewProj();
					if (hzbHist.valid) // 初回/リサイズ/カメラカットは prev 未確定 → テストしない
					{
						cullView.hzb = hzbHist.prev;
						cullView.hzbWidth = hzbW;
						cullView.hzbHeight = hzbH;
						cullView.hzbMipCount = hzbLevels;
						cullView.occlusionEnabled = true;
						cullView.occlusionDebug = GCVarVisBufferOcclusionDebug.Get() != 0; // 赤塗り可視化(カリングしない)
					}
				}

				// **二相オクルージョン(Phase B)**: occlusion 有効かつ debug でなく、かつ明示的に有効化時のみ。
				//   相1: 前フレーム Hi-Z でカリング → ラスタ(depth1 のみ使う)。安定オクルーダが全部入る。
				//   相2: depth1 から今フレーム Hi-Z を作り、それで再カリング → ラスタ(最終)。
				// 既定は単相(Phase A)。Phase B は過剰カリングの既知問題があるため CVar の裏に退避。
				// HW(メッシュシェーダ)か SW(Nanite 型 64bit アトミック)でラスタする。SW は
				// r.VisBuffer.SwRaster かつ対応 GPU のときだけ(未対応は _visBufferSwRasterPass が nullptr)。
				//   0=HW / 1=全 SW / 2=ハイブリッド(小クラスタ=SW・大クラスタ=HW を投影半径閾値で分類しマージ)。
				const int swRasterMode{ _visBufferSwRasterPass != nullptr ? GCVarVisBufferSwRaster.Get() : 0 };
				const bool swRasterAll{ swRasterMode == 1 };
				const bool hybrid{ swRasterMode == 2 };
				// ハイブリッド分類はカリング(CsMeshletCull)が slotClass へ1回だけ書き、両ラスタは読むだけ
				// (HW/SW で式を再計算すると FMA 契約差で閾値ちょうどのクラスタが食い違う=穴/二重描画)。
				cullView.swPixelThreshold = hybrid ? GCVarVisBufferSwPixelThreshold.Get() : 0.0f;
				const uint32_t materialBufferSrv{ scene->GetMaterialSystem().BufferSrvIndex() };
				// Overdraw 可視化のときだけ HW ラスタ PS が画素毎カウンタを計上する(他モードはコストゼロ)。
				const bool countOverdraw{ view.Settings().viewMode == ViewMode::Overdraw };
				const auto rasterize = [&](const MeshletCullOutputs& cull, const Matrix44f& rasterViewProj) -> VisBufferOutput
				{
					if (swRasterAll)
					{
						VisBufferOutput sw{ _visBufferSwRasterPass->AddPass(
							graph, width, height, *meshletScene, cull, rasterViewProj) };
						// SW は masked スロットを描かない契約 → HW のマスクラスタ(バケット毎 dispatch)を追記。
						_visBufferPass->AddMaskedPass(graph, *meshletScene, cull, sw, rasterViewProj, materialBufferSrv,
							view.TimeSeconds());
						return sw;
					}
					// HW ラスタ。hybrid 時はカリングが分類した SW スロット(cull.slotClass)を SW に譲る
					// (masked バケットは AddPass 内で opaque の後にバケット毎 dispatch される)。
					VisBufferOutput hw{ _visBufferPass->AddPass(graph, width, height, *meshletScene, cull,
						rasterViewProj, hybrid, materialBufferSrv, view.TimeSeconds(), countOverdraw) };
					if (hybrid)
					{
						// SW スロットを SW でラスタし、HW ターゲットへ深度テスト Greater でマージ追記(各クラスタ 1 回描き)。
						_visBufferSwRasterPass->AddMergePass(graph, width, height, *meshletScene, cull,
							rasterViewProj, hw);
					}
					return hw;
				};
				// **二相 render-once(Phase B)**: 各クラスタ 1 回描き。相1=最終ターゲットへ・相2=落選分だけ追記。
				// append/merge は経路が複雑なので二相は純 HW(mode 0)のときだけ(SW/hybrid は単相へ落とす)。
				const bool twoPhase{ cullView.occlusionEnabled && !cullView.occlusionDebug && swRasterMode == 0
					&& GCVarVisBufferOcclusionTwoPhase.Get() != 0 };

				MeshletCullOutputs cullOutputs{};
				VisBufferOutput visBuffer{};
				bool historyHzbWritten{ false };  // 二相 = 履歴 cur へ Hi-Z を書き済み
				bool legacyComposited{ false };   // インターリーブ順 = リゾルブ+レガシー合成済み
				// **インターリーブ順(MPH p51 の Main→Std→GenHZB→Fix)**: 相1リゾルブ→レガシー描画→
				// (相1+レガシー深度)から Hi-Z →相2、の順にする。レガシー(スキンメッシュ/masked 除外分)が
				// 相2のオクルーダに入る = キャラの後ろの復活クラスタを無駄に描かない。相2は payload を
				// クリアしてから追記し、専用の追記リゾルブが相2勝ち画素だけ再評価する(= レガシー画素を
				// 踏まない。MPH の PatchVIS ステンシルの代わりにクリア+2回目リゾルブで実現)。
				// Meshlet/PipelineAttribution 可視化はフル payload が要る(相2クリアで消える)ので従来順へ落とす。
				const bool interleaved{ twoPhase
					&& view.Settings().viewMode != ViewMode::Meshlet
					&& view.Settings().viewMode != ViewMode::PipelineAttribution };
				if (twoPhase)
				{
					// 相1: 前フレーム Hi-Z カリング + occluded を deferred へ退避 → **最終ターゲットへ描く(保持)**。
					MeshletCullViewParams phase1View{ cullView };
					phase1View.twoPhaseDeferred = true;
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, phase1View);
					visBuffer = rasterize(cullOutputs, view.ViewProj()); // 相1 raster(Clear_Store・保持)
					if (interleaved && cullOutputs.capacity > 0)
					{
						// 相1リゾルブ(G-Buffer MRT 生成)→ レガシー追記合成(深度テストで手前勝ち)。
						gbuffer = _visBufferResolvePass->AddPass(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.ViewProj(), cullView.cameraPos,
							materialBufferSrv, view.TimeSeconds());
						AddGBufferDrawPass(graph, gbuffer, gbufferPackets);
						legacyComposited = true;
					}
					// 今フレーム Hi-Z(hzb1)を**履歴 cur へ直接**書く(SPD は毎フレームこの 1 本に統合)。
					// インターリーブ順ではレガシー深度も入っている = 相2のカリングと次フレーム相1の
					// オクルーダにレガシーが効く。残る保守性は「相2 復活分が次フレーム prev に入らない」のみ。
					_hzbPass->AddPassInto(graph, visBuffer.depth, width, height, hzbCur, hzbLevels);
					historyHzbWritten = true;
					phase1HzbTexture = hzbCur;
					phase1HzbMips = hzbLevels;
					// 相2: deferred を hzb1 で再判定 → 復活分を相1の密リスト末尾へ**追記詰め**([n1, n1+n2))。
					MeshletCullViewParams hzb1View{ cullView };
					hzb1View.hzb = hzbCur;
					hzb1View.hzbWidth = HzbPass::HalfDimension(width);
					hzb1View.hzbHeight = HzbPass::HalfDimension(height);
					hzb1View.hzbMipCount = hzbLevels;
					hzb1View.prevViewProj = unjitteredViewProj; // hzb1 は今フレーム = 現在の unjittered 行列
					const MeshletDeferredCullOutputs deferredOut{
						_meshletCullPass->AddDeferredCullPass(graph, *meshletScene, cullOutputs, hzb1View) };
					// 相2 raster: 復活分だけを同ターゲットへ **追記** = 各クラスタ 1 回描き。
					// 密リスト(cullOutputs.visibleList)の追記領域を slotBase=counters[byte8] で描く。
					if (deferredOut.meshDispatchArgs.IsValid())
					{
						// インターリーブ順では相2 を専用 payload へ描き、本体へは非 0 画素だけ合流する
						// (本体 VisBuffer = 相1+相2 の最終状態。ピッキング / デバッグビュー / velocity が読む契約)。
						const RGTextureHandle phase2Payload{ _visBufferPass->AddAppendPass(graph, *meshletScene,
							cullOutputs.visibleList, deferredOut.meshDispatchArgs, cullOutputs.counters,
							cullOutputs.capacity, visBuffer, view.ViewProj(), materialBufferSrv, view.TimeSeconds(),
							/*separatePayload=*/legacyComposited) };
						meshletVelocityDraw.deferredArgs = deferredOut.meshDispatchArgs; // velocity も復活分を描く
						if (legacyComposited)
						{
							// 相2の追記リゾルブ: 相2 専用 payload(相2 が勝った画素だけ非 0)を読み、その画素だけ
							// G-Buffer を上書き(Load_Store)。相1 の stale payload でレガシー画素を踏まない。
							VisBufferOutput phase2Only{ visBuffer };
							phase2Only.visBuffer = phase2Payload;
							_visBufferResolvePass->AddAppendPass(graph, width, height,
								*meshletScene, cullOutputs, phase2Only, view.ViewProj(), cullView.cameraPos,
								materialBufferSrv, view.TimeSeconds(), gbuffer);
						}
					}
				}
				else
				{
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, cullView);
					visBuffer = rasterize(cullOutputs, view.ViewProj());
				}

				if (cullOutputs.capacity > 0)
				{
					visBufferTexture = visBuffer.visBuffer;
					gbufferProduct.overdrawBuffer = visBuffer.overdraw;
					meshletCull = cullOutputs;
					// velocity(TAA)用: 可視リストを MS 再ラスタして動的インスタンスのモーションを書く。
					// レガシー velocity は depth EQUAL 前提でメッシュレット深度(DAG cut+MS 変換)と不一致のため
					// (picking と同じ崩れ方)、meshlet 分はこちらが描く。SW/hybrid ラスタ時は SW 画素の深度が
					// MS 再ラスタと一致せず部分的に欠ける(既定 OFF のオプトインモードの既知制限)。
					meshletVelocityDraw.scene = meshletScene;
					meshletVelocityDraw.visibleList = cullOutputs.visibleList;
					meshletVelocityDraw.meshDispatchArgs = cullOutputs.meshDispatchArgs;
					meshletVelocityDraw.counters = cullOutputs.counters;
					meshletVelocityDraw.capacity = cullOutputs.capacity;
					if (!legacyComposited)
					{
						gbuffer = _visBufferResolvePass->AddPass(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.ViewProj(), cullView.cameraPos,
							scene->GetMaterialSystem().BufferSrvIndex(), view.TimeSeconds());
						// レガシー(非メッシュレット)残を同じターゲットへ通常 depth test で追記合成。
						AddGBufferDrawPass(graph, gbuffer, gbufferPackets);
					}
					// 今フレームの最終深度(メッシュレット + レガシー)から Hi-Z を生成し履歴 cur へ書く。
					// 次フレームの相1 がこれを prev として引く。オクルーダにレガシーも含める。
					if (hzbCur.IsValid() && !historyHzbWritten)
					{
						_hzbPass->AddPassInto(graph, gbuffer.depth, width, height, hzbCur, hzbLevels);
					}
					// occlusion 判定の集計ダンプ(occlusionDebug 時のみ。over-cull の原因特定用)。
					if (GCVarVisBufferOcclusionDebug.Get() != 0)
					{
						AddOcclusionProbeReadback(graph, cullOutputs, ctx.state);
					}
					gbufferFromVisBuffer = true;
				}
			}
		}
		if (!gbufferFromVisBuffer)
		{
			gbuffer = AddGBufferPass(graph, width, height, gbufferPackets);
		}
		ctx.Write<GBufferProduct>(gbufferProduct);
		ctx.Write<MeshletCullProduct>(meshletCullProduct);
	}

	void GBufferNode::AddOcclusionProbeReadback(RenderGraph& graph, const MeshletCullOutputs& cullOutputs, RenderViewState& state)
	{
		if (!cullOutputs.occlusionProbe.IsValid())
		{
			return;
		}
		constexpr uint32_t kSlots{ 4 };
		constexpr uint32_t kBytes{ 256 };
		RenderViewState::OcclusionProbeState& probeState{ state.occlusionProbe };
		if (!probeState.readback.IsValid())
		{
			probeState.readback = _device.CreateBuffer({ .sizeInBytes = kSlots * kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"OcclusionProbeReadback" });
		}
		const uint32_t writeSlot{ static_cast<uint32_t>(probeState.frame % kSlots) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OcclusionProbeReadback", probeState.readback,
			rhi::BufferDesc{ .sizeInBytes = kSlots * kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct ProbeCopyData { RGBufferReadAccess probe{}; };
		const rhi::BufferHandle target{ probeState.readback };
		graph.AddComputePass<ProbeCopyData>(u8"OcclusionProbeCopy",
			[&](ComputePassBuilder& builder, ProbeCopyData& data)
			{
				data.probe = builder.Read(cullOutputs.occlusionProbe, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[target, writeSlot](const RenderGraphRegistry& registry, const ProbeCopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(target, writeSlot * kBytes, registry.GetBuffer(data.probe), 0, kBytes);
			});

		if (probeState.frame >= kSlots)
		{
			const uint32_t readSlot{ static_cast<uint32_t>((probeState.frame + 1) % kSlots) };
			const auto* u{ reinterpret_cast<const uint32_t*>(
				static_cast<const uint8_t*>(_device.GetMappedAddress(probeState.readback)) + readSlot * kBytes) };
			const auto asF{ [](uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; } };
			const uint32_t occluded{ u[0] };
			const uint32_t tested{ u[1] };
			const float minFar{ u[6] == 0xFFFFFFFFu ? -1.0f : asF(u[6]) };
			const float maxFar{ asF(u[7]) };
			const float minNear{ u[8] == 0xFFFFFFFFu ? -1.0f : asF(u[8]) };
			const float maxNear{ asF(u[9]) };
			ZEN_LOG(LogVisBuffer, Info,
				u8"[OcclusionProbe] occluded={Occ}/tested={Tested} skip(near={R1} corner={R3} offscreen={R4} coarse={R5}) far=[{FarMin}..{FarMax}] near=[{NearMin}..{NearMax}]",
				occluded, tested, u[2], u[3], u[4], u[22], minFar, maxFar, minNear, maxNear);
			const uint32_t* mh{ u + 10 }; // mip histogram [0..11]
			ZEN_LOG(LogVisBuffer, Info,
				u8"[OcclusionProbe] mipHisto 0:{M0} 1:{M1} 2:{M2} 3:{M3} 4:{M4} 5:{M5} 6:{M6} 7:{M7} 8:{M8} 9:{M9} 10:{M10} 11:{M11}",
				mh[0], mh[1], mh[2], mh[3], mh[4], mh[5], mh[6], mh[7], mh[8], mh[9], mh[10], mh[11]);
			const uint32_t samples{ (std::min)(u[5], 4u) };
			for (uint32_t i = 0; i < samples; ++i)
			{
				const uint32_t* r{ u + 24 + i * 8 }; // record: reason,mip,near,far,uvMinX,uvMinY,uvMaxX,uvMaxY
				ZEN_LOG(LogVisBuffer, Info,
					u8"[OcclusionProbe] sample{Idx}: reason={Reason} mip={Mip} near={Near} far={Far} uv=[{UMinX},{UMinY}..{UMaxX},{UMaxY}]",
					i, r[0], r[1], asF(r[2]), asF(r[3]), asF(r[4]), asF(r[5]), asF(r[6]), asF(r[7]));
			}
		}
		++probeState.frame;
	}

}
