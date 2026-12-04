#include "GBufferRenderer.h"
#include "../PipelineCommon.h"
#include "../FrameBlackboardTypes.h"
#include "GBufferRenderer.h"
#include "SkyRenderer.h"

#include "../../Common/HzbPass.h"
#include "../../GBuffer/GBufferPass.h"
#include "../../VisBuffer/MeshletCullPass.h"
#include "../../VisBuffer/MeshletScene.h"
#include "../../VisBuffer/MeshletStats.h"
#include "../../VisBuffer/MeshletInstanceVisibilityPass.h"
#include "../../VisBuffer/VisBufferPass.h"
#include "../../VisBuffer/VisBufferSwRasterPass.h"
#include "../../VisBuffer/VisBufferResolvePass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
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
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// 1 回だけの操作なので CVar ではなくコマンド(描画側が CVar を書き戻さない。要求の名前はコマンド → 描画が 1 回だけ引き取る)。
		std::mutex g_rawDumpRequestMutex{};
		String g_rawDumpRequest{};
		ConsoleCommand g_cmdVisBufferDumpRaw{
			u8"r.VisBuffer.DumpRaw",
			u8"診断: 次の Lit 主ビューの VisBuffer/深度/GBuffer/可視リストを ProjectSaved/VisBufferRaw へ1回保存する。"
			u8" r.VisBuffer.DumpRaw <識別名>(英数字・_・-だけ。例: r.VisBuffer.DumpRaw full01。引数なし / 0 = 要求を取り消す)。GPU完了まで数フレーム描画を続ける",
			[](Span<const StringView> args)
			{
				const std::lock_guard lock{ g_rawDumpRequestMutex };
				g_rawDumpRequest = (args.empty() || args[0] == StringView{ u8"0" }) ? String{} : String{ args[0] };
			}
		};
		CVarInt GCVarVisBufferSwPartialTiles(u8"r.VisBuffer.SwRaster.PartialTiles", 0,
			u8"ハイブリッドの SW クリア・合成を、対象クラスタが触れるタイルだけで行う(1=部分処理、0=全面処理。比較用、既定0)");
		CVarInt GCVarVisBufferSwFirst(u8"r.VisBuffer.SwRaster.SwFirst", 0,
			u8"ハイブリッドを SW→合成→HW の順で描く(1=SW先行、0=HW先行。比較用、既定0)。同値深度では先行側を保持する");
		CVarInt GCVarVisBufferOcclusionClampToScreen(u8"r.VisBuffer.Occlusion.ClampToScreen", 1,
			u8"メインビューの遮蔽の判定で、画面に一部かかるクラスタも画面の中の部分の矩形で判定する(1 = 既定)。0 = 画面からはみ出す物は判定せず可視"
			u8"(旧既定)。二相のときだけ効く(MeshletCookQuality.md §28)");
		CVarInt GCVarVisBufferOcclusionExactSphere(u8"r.VisBuffer.Occlusion.ExactSphere", 1,
			u8"メインビューの遮蔽の判定で、クラスタの球の画面の矩形を球の接線から厳密に求める(1 = 既定。透視だけ。正射影は 8 隅のまま)。"
			u8"0 = 球を包む立方体の 8 隅の矩形(旧既定・広い)。MeshletCookQuality.md §28");
		CVarInt GCVarVisBufferOcclusionVertexRefine(u8"r.VisBuffer.Occlusion.VertexRefine", 0,
			u8"メインビューの遮蔽の判定で、球で隠れていないクラスタを頂点を投影した矩形と最も近い頂点の深度で判定し直す(1 = On。既定 0)。"
			u8"透視だけ。スキン・風・インポスタは球のまま。相 2 も同じ判定。MeshletCookQuality.md §31");
		CVarInt GCVarVisBufferOcclusionProbeTexels(u8"r.VisBuffer.Occlusion.ProbeTexels", 4,
			u8"メインビューの遮蔽の判定で読む Hi-Z のテクセルの 1 辺の上限(4 = 既定 = 矩形が 4×4 テクセル以内に収まる最も細かい mip。"
			u8"1〜63 = 1 辺がこの数以内に収まる限り細かい mip へ下げる。0 = 従来(2×2 の mip、1 段細かい mip で 4×4 に収まればそちら)。"
			u8"透視・正射影の主ビュー(影は対象外)。従来の mip で隠れなかった物だけを細かい mip で判定し直す)。MeshletCookQuality.md §31");
		CVarInt GCVarVisBufferOcclusionClusterBox(u8"r.VisBuffer.Occlusion.ClusterBox", 1,
			u8"メインビューの遮蔽の判定で、球で隠れていないクラスタを cook のクラスタの箱(8 隅)で判定し直す(1 = On = 既定(2026-11-09)。0 = 球だけ)。"
			u8"透視・正射影の主ビュー。箱の無い古い cook・スキン・インポスタは球のまま。相 2 も同じ判定。RenderPipeline.md §2-1-h");
		CVarInt GCVarVisBufferConeCull(u8"r.VisBuffer.ConeCull", 1,
			u8"メインビューのクラスタの背面の法錐カリング(1 = 既定)。0 = しない(遮蔽の効きを法錐なしで数える計測用。MeshletCookQuality.md §31)");
	}

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogVisBuffer, Info, All);

	struct GBufferRenderer::RawDumpState final
	{
		struct Item final
		{
			const char8_t* name{};
			const char* format{};
			RGTextureHandle texture{};
			RGBufferHandle buffer{};
			rhi::TextureUploadLayout layout{};
			uint64_t offset{};
			uint64_t bytes{};
		};
		std::array<Item, 6> items{};
		// CPU 側で採取した付帯ファイル(GPU の読み戻しを待たずに揃う。メッシュレットのインスタンス表・メッシュ表・資産の Guid)。
		// 画素 → payload のスロット → visibleList の {instance, meshlet} → インスタンスの行列・メッシュの資産 → cook の誤差球、を外で辿るため
		// (MeshletCookQuality.md §104: 返す誤差の値 対 画の差)。
		std::vector<std::pair<std::u8string, std::vector<std::byte>>> cpuFiles{};
		rhi::BufferHandle readback{};
		uint64_t frameIndex{};
		bool recorded{ false };
		Path directory{};
		std::string metadata{};
	};

	GBufferRenderer::GBufferRenderer(const RenderPipelineBuildContext& context)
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
		_meshletStats = std::make_unique<MeshletStats>(context.device, context.shaders, context.psoCache);
		_instanceVisibilityPass = std::make_unique<MeshletInstanceVisibilityPass>(context.device, context.shaders, context.psoCache);
	}

	GBufferRenderer::~GBufferRenderer()
	{
		if (_rawDump)
		{
			ZEN_LOG(LogVisBuffer, Warning, u8"[VisBufferRaw] GPU完了の消費前に終了しました: {Path}", _rawDump->directory.c_str());
			_device.DestroyBuffer(_rawDump->readback);
		}
	}

	void GBufferRenderer::AddPasses(RenderFrame& ctx)
	{
		ConsumeRawDump(ctx.frameIndex);
		const FrameDrawLists& drawLists{ ctx.blackboard.Get<FrameDrawLists>() };
		FrameGBuffer& gbufferProduct{ ctx.blackboard.Create<FrameGBuffer>() };
		FrameMeshletCull& meshletCullProduct{ ctx.blackboard.Create<FrameMeshletCull>() };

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
		std::optional<MeshletCullViewParams> dumpCullView{}; // 診断のダンプに LOD 選択のカメラ係数を残す(VisBuffer 経路のときだけ)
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
				// ラスタ/リゾルブは従来通りジッタ入り view.GetViewProj()(描画・深度復元との整合)。
				Matrix44f unjitteredClip{ view.GetViewToClip() };
				{
					float m[16];
					std::memcpy(m, &unjitteredClip, sizeof(m));
					// 注入側(ViewportRenderer)の逆操作。注入列は投影で異なる:
					// 透視(m[11]=-1)= 列 2 減算 / 正射影(m[11]=0)= 列 3(平行移動)加算。
					if (m[11] != 0.0f)
					{
						m[8] += view.GetJitterX();
						m[9] += view.GetJitterY();
					}
					else
					{
						m[12] -= view.GetJitterX();
						m[13] -= view.GetJitterY();
					}
					std::memcpy(&unjitteredClip, m, sizeof(m));
				}
				const Matrix44f unjitteredViewProj{ unjitteredClip * view.GetWorldToView() };

				MeshletCullViewParams cullView{};
				BuildMeshletFrustumPlanes(unjitteredViewProj, cullView.frustumPlanes);
				cullView.cameraPos = view.GetCameraPosition();
					// 透視の投影誤差は焦点距離[px]と、LOD 球全体の奥行き・視線角の上界から換算する。
				// 正射影は距離不変で 0.5·画面高/halfHeight = px/world がそのまま係数(orthoLod)。
				cullView.lodScale = 0.5f * static_cast<float>(height) * ProjectionScaleY(unjitteredClip);
				cullView.orthoLod = IsOrthographicProjection(unjitteredClip);
				cullView.viewForward = view.GetCameraForward();
				cullView.lodPixelThreshold = GCVarVisBufferLodError.Get();
				cullView.occlusionMinHzbTexels = static_cast<uint32_t>((std::max)(1, GCVarVisBufferOcclusionMinTexels.Get()));
				cullView.clusterLodEnabled = GCVarVisBufferClusterLod.Get() != 0;
				cullView.hierarchyCull = static_cast<uint32_t>((std::clamp)(GCVarMeshletHierarchyCull.Get(), 0, 2)); // Docs/Design/MeshletHierarchyCull.md
				cullView.hierarchyNodeOcclusion = static_cast<uint32_t>((std::clamp)(GCVarMeshletHierarchyCullOcclusion.Get(), 0, 3)); // 同 §9
				dumpCullView = cullView;
				// メッシュのページストリーミング(Docs/Design/MeshStreaming.md §7): メインビューのカリングが使用 / 要求リストを書く。
				// コピーと公開はリストのクリア・カリングより前(グラフごとに 1 回)。
				MeshStreamer* const meshStreamer{ meshletScene->Streamer() };
				if (meshStreamer != nullptr)
				{
					meshStreamer->AddUploadPasses(graph);
					cullView.streamingFeedback = meshStreamer->BeginFeedback(graph);
				}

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
					const HistoryTextureHandles hzbHist{ hzbHistory.Import(graph, hzbDesc, view.GetHistoryKey()) };
					hzbCur = hzbHist.cur;
					cullView.prevViewProj = view.GetPrevViewProj();
					if (hzbHist.valid) // 初回/リサイズ/カメラカットは prev 未確定 → テストしない
					{
						cullView.hzb = hzbHist.prev;
						cullView.hzbWidth = hzbW;
						cullView.hzbHeight = hzbH;
						cullView.hzbMipCount = hzbLevels;
						cullView.occlusionEnabled = true;
						cullView.occlusionDebug = view.GetSettings().occlusionDebug != 0; // 赤塗り可視化(カリングしない)
					}
				}

				// **二相オクルージョン(Phase B)**: occlusion 有効かつ debug でなく、HW ラスタ(SwRaster 0)か hybrid(2)のとき
				// (r.VisBuffer.Occlusion.TwoPhase。既定 1)。
				//   相1: 前フレーム Hi-Z でカリング → ラスタ(depth1 のみ使う)。安定オクルーダが全部入る。
				//   相2: depth1 から今フレーム Hi-Z を作り、それで再カリング → ラスタ(最終)。
				// hybrid は相1 を HW + SW(合成まで)で描き、相2 の復活は全部 HW で追記する(RenderPipeline.md §2-1-l「hybrid の二相」)。
				// 全 SW(1)は単相(Phase A)。単相は動いて新たに見えたものが 1 フレーム遅れて出る。
				// HW(メッシュシェーダ)か SW(Nanite 型 64bit アトミック)でラスタする。SW は
				// r.VisBuffer.SwRaster かつ対応 GPU のときだけ(未対応は _visBufferSwRasterPass が nullptr)。
				//   0=HW / 1=全 SW / 2=ハイブリッド(小クラスタ=SW・大クラスタ=HW を投影半径閾値で分類しマージ)。
				const int32_t swRasterMode{ _visBufferSwRasterPass != nullptr ? static_cast<int32_t>(GCVarVisBufferSwRaster.Get()) : 0 };
				const bool swRasterAll{ swRasterMode == 1 };
				meshletCullProduct.swRasterAll = swRasterAll; // RasterClass デバッグビューの色分け
				const bool hybrid{ swRasterMode == 2 };
				// ハイブリッド分類はカリング(CsMeshletCull)が slotClass へ1回だけ書き、両ラスタは読むだけ
				// (HW/SW で式を再計算すると FMA 契約差で閾値ちょうどのクラスタが食い違う=穴/二重描画)。
				cullView.swPixelThreshold = hybrid ? GCVarVisBufferSwPixelThreshold.Get() : 0.0f;
				// SW ラスタの wave 詰め(r.VisBuffer.SwRaster.WavePack): ラスタの版とカリングの起動の引数(ceil(SW 担当 / 1 グループのクラスタ数))を
				// 同じフレームでそろえる(Docs/Design/RenderPipeline.md §2-1-l)。
				if (_visBufferSwRasterPass != nullptr)
				{
					// スキャンライン版(r.VisBuffer.SwRaster.Scanline。結果は矩形版とバイト一致。全 SW・ハイブリッドの両方)。
					_visBufferSwRasterPass->SetScanline(GCVarVisBufferSwRasterScanline.Get() != 0);
					_visBufferSwRasterPass->SetPartialTiles(GCVarVisBufferSwPartialTiles.Get() != 0);
				}
				if (hybrid)
				{
					_visBufferSwRasterPass->SetWavePack(GCVarVisBufferSwRasterWavePack.Get() != 0);
					cullView.swClustersPerGroup = _visBufferSwRasterPass->SwClustersPerGroup();
					if (GCVarVisBufferSwPartialTiles.Get() != 0 && cullView.swPixelThreshold > 0.0f)
					{
						// SW 分類時に範囲の印を付ける。初期化はカリングのインスタンス判定に同居する。
						cullView.swTileMarks = VisBufferSwRasterPass::CreateTileMarks(graph, width, height);
						cullView.swTileViewProj = view.GetViewProj(); // 実際にラスタするジッタ込みの行列。
						cullView.swTileWidth = width;
						cullView.swTileHeight = height;
					}
				}
				const MaterialBufferRef materialBuffer{ scene->GetMaterialSystem().GraphRef(graph) };
				// Overdraw 可視化のときだけ HW ラスタ PS が画素毎カウンタを計上する(他モードはコストゼロ)。
				const bool countOverdraw{ view.GetSettings().viewMode == ViewMode::Overdraw };
				const auto rasterize = [&](const MeshletCullOutputs& cull, const Matrix44f& rasterViewProj) -> VisBufferOutput
				{
					if (swRasterAll)
					{
						VisBufferOutput sw{ _visBufferSwRasterPass->AddPass(
							graph, width, height, *meshletScene, cull, rasterViewProj) };
						// SW は masked スロットを描かない契約 → HW のマスクラスタ(バケット毎 dispatch)を追記。
						_visBufferPass->AddMaskedPass(graph, *meshletScene, cull, sw, rasterViewProj, materialBuffer,
							view.GetTimeSeconds());
						return sw;
					}
					if (hybrid && cull.slotClass.IsValid() && GCVarVisBufferSwFirst.Get() != 0)
					{
						// SW の合成で最終ターゲットを初期化し、その深度を使って HW を追記する。
						// SW が 0 件でも合成パスの Clear_Store が背景を初期化する。
						const VisBufferOutput target{ _visBufferPass->CreateOutput(graph, width, height, countOverdraw) };
						_visBufferSwRasterPass->AddMergePass(graph, width, height, *meshletScene, cull,
							rasterViewProj, target, true, cullView.swTileMarks);
						_visBufferPass->AddRasterToTargetPass(graph, *meshletScene, cull, target,
							rasterViewProj, true, materialBuffer, view.GetTimeSeconds());
						return target;
					}
					// HW ラスタ。hybrid 時はカリングが分類した SW スロット(cull.slotClass)を SW に譲る
					// (masked バケットは AddPass 内で opaque の後にバケット毎 dispatch される)。
					VisBufferOutput hw{ _visBufferPass->AddPass(graph, width, height, *meshletScene, cull,
						rasterViewProj, hybrid, materialBuffer, view.GetTimeSeconds(), countOverdraw) };
					if (hybrid)
					{
						// SW スロットを SW でラスタし、HW ターゲットへ深度テスト Greater でマージ追記(各クラスタ 1 回描き)。
						_visBufferSwRasterPass->AddMergePass(graph, width, height, *meshletScene, cull,
							rasterViewProj, hw, false, cullView.swTileMarks);
					}
					return hw;
				};
				// **二相 render-once(Phase B)**: 各クラスタ 1 回描き。相1=最終ターゲットへ・相2=落選分だけ追記。
				// HW(mode 0)と hybrid(mode 2)。hybrid の相1 は rasterize の中で SW を合成まで済ませる = 下の hzb1(とインターリーブ順の
				// 深度の写し)は合成の後の深度から作る(相1 の SW を Hi-Z に入れる。入らないと相2 で過剰に残る)。相2 の復活は全部 HW
				// (AddAppendPass。SW の合成を 2 回にしない)。全 SW(mode 1)は単相のまま。
				const bool twoPhase{ cullView.occlusionEnabled && !cullView.occlusionDebug && swRasterMode != 1
					&& GCVarVisBufferOcclusionTwoPhase.Get() != 0 };
				// 画面に一部かかるクラスタも、画面の中の部分で遮蔽を判定する(既定 On。二相のときだけ = 相1 で落ちた物は相2 が今フレームの
				// Hi-Z で判定し直す。MeshletCookQuality.md §28)。値は粗さの閾値の最上位 bit(kHzbProbeClampToScreen)で運ぶ。
				if (twoPhase && GCVarVisBufferOcclusionClampToScreen.Get() != 0)
				{
					cullView.occlusionMinHzbTexels |= 0x80000000u;
				}
				if (GCVarVisBufferOcclusionExactSphere.Get() != 0)
				{
					cullView.occlusionMinHzbTexels |= 0x40000000u; // kHzbProbeExactSphere
				}
				// 遮蔽の判定の opt-in と診断(MeshletCookQuality.md §31)。粗さの閾値は下位 24 bit(上は bit の置き場)。
				cullView.occlusionMinHzbTexels = (cullView.occlusionMinHzbTexels & 0xC0000000u)
					| (std::min)(cullView.occlusionMinHzbTexels & 0x3FFFFFFFu, 0x00FFFFFFu);
				cullView.occlusionMinHzbTexels |= static_cast<uint32_t>((std::clamp)(GCVarVisBufferOcclusionProbeTexels.Get(), 0, 63)) << 24; // kHzbProbeSpanShift
				cullView.occlusionVertexRefine = GCVarVisBufferOcclusionVertexRefine.Get() != 0;
				cullView.occlusionClusterBox = GCVarVisBufferOcclusionClusterBox.Get() != 0;
				cullView.coneCullEnabled = GCVarVisBufferConeCull.Get() != 0;
				// viewport.occlusiondebug 2 = 分類の診断: 二相の既定と同じ判定(画面の中の部分の矩形)で、代わりの判定の結果も数える。
				const bool occlusionClassify{ cullView.occlusionDebug && view.GetSettings().occlusionDebug == 2 };
				if (occlusionClassify)
				{
					cullView.occlusionClassify = true;
					cullView.classifyWidth = width;
					cullView.classifyHeight = height;
					if (GCVarVisBufferOcclusionClampToScreen.Get() != 0)
					{
						cullView.occlusionMinHzbTexels |= 0x80000000u; // kHzbProbeClampToScreen
					}
				}

				MeshletCullOutputs cullOutputs{};
				VisBufferOutput visBuffer{};
				// 描画量の計数(stats.Meshlet): MaxFramesInFlight 前の結果を読んで集計・ログ(無効なら何もしない)。
				_meshletStats->BeginFrame(view.GetFrameIndex());
				// インスタンスごとの可視性: MaxFramesInFlight 前の結果を view 状態へ展開する(テクスチャストリーミングの見積もりが次のフレームで読む)。
				_instanceVisibilityPass->Resolve(*meshletScene, ctx.state, view.GetFrameIndex());
				cullView.audit = _meshletStats->DumpRequested(); // 監査(MeshletHierarchyCull.md §13): 書き出しのフレームの主ビュー相 1
				bool historyHzbWritten{ false };  // 二相 = 履歴 cur へ Hi-Z を書き済み
				bool legacyComposited{ false };   // インターリーブ順 = レガシーを相1 直後に描き済み(リゾルブは相2 の後)
				RGTextureHandle interleavedPreLegacyDepth{}; // インターリーブ順: レガシー描画前の深度(レガシー無し = 無効)
				RGTextureHandle interleavedPhase2Payload{};  // インターリーブ順: 相2 専用 payload(相2 なし = 無効)
				// **インターリーブ順(MPH p51 の Main→Std→GenHZB→Fix)**: 相1ラスタ→レガシー描画→
				// (相1+レガシー深度)から Hi-Z →相2→リゾルブ(1 回)、の順にする。レガシー(スキンメッシュ/masked
				// 除外分)が相2のオクルーダに入る = キャラの後ろの復活クラスタを無駄に描かない。相2は専用 payload へ
				// 描いて本体へ合流し、リゾルブは「レガシー描画前の深度と違う かつ 相2 payload が無い」画素(= レガシーが
				// 勝った画素)を除いて全画素を 1 回で評価する(MPH の PatchVIS ステンシルの代わり)。
				// Meshlet/PipelineAttribution 可視化はフル payload が要る(相2クリアで消える)ので従来順へ落とす。
				const bool interleaved{ twoPhase
					&& view.GetSettings().viewMode != ViewMode::Meshlet
					&& view.GetSettings().viewMode != ViewMode::PipelineAttribution };
				if (twoPhase)
				{
					// 相1: 前フレーム Hi-Z カリング + occluded を deferred へ退避 → **最終ターゲットへ描く(保持)**。
					MeshletCullViewParams phase1View{ cullView };
					phase1View.twoPhaseDeferred = true;
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, phase1View);
					_meshletStats->AddCount(graph, *meshletScene, cullOutputs, cullOutputs.meshDispatchArgs,
						/*appendRange*/ false, /*swSplit*/ cullOutputs.swDispatchArgs.IsValid(), MeshletStats::Slot::MainPhase1);
					visBuffer = rasterize(cullOutputs, view.GetViewProj()); // 相1 raster(Clear_Store・保持。hybrid は SW の合成まで)
					if (interleaved && cullOutputs.capacity > 0)
					{
						// レガシー(非メッシュレット)を相1 ラスタ直後に描く(深度テストで手前勝ち。相2 のオクルーダに入る)。
						// リゾルブは相2 の後に 1 回だけ(下)= リゾルブの後ろにグラフィックスの G-Buffer 書き込みが残らない。
						// クリアはレガシー描画の Clear_Store が兼ねる(レガシー無しならここでクリア)。
						gbuffer = _visBufferResolvePass->CreateTargets(graph, width, height, visBuffer,
							/*clear*/ gbufferPackets.empty());
						if (!gbufferPackets.empty())
						{
							interleavedPreLegacyDepth = _visBufferResolvePass->AddCaptureDepthPass(
								graph, width, height, visBuffer.depth);
							AddGBufferDrawPass(graph, gbuffer, gbufferPackets, /*clearTargets*/ true);
						}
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
						_meshletStats->AddCount(graph, *meshletScene, cullOutputs, deferredOut.meshDispatchArgs,
							/*appendRange*/ true, /*swSplit*/ false, MeshletStats::Slot::MainPhase2);
						// インターリーブ順では相2 を専用 payload へ描き、本体へは非 0 画素だけ合流する
						// (本体 VisBuffer = 相1+相2 の最終状態。ピッキング / デバッグビュー / velocity が読む契約)。
						const RGTextureHandle phase2Payload{ _visBufferPass->AddAppendPass(graph, *meshletScene,
							cullOutputs.visibleList, deferredOut.meshDispatchArgs, cullOutputs.counters,
							cullOutputs.capacity, visBuffer, view.GetViewProj(), materialBuffer, view.GetTimeSeconds(),
							/*separatePayload=*/legacyComposited) };
						meshletVelocityDraw.deferredArgs = deferredOut.meshDispatchArgs; // velocity も復活分を描く
						if (legacyComposited)
						{
							// リゾルブのレガシー判定用: 相2 がレガシーの手前で勝った画素は深度が変わってもリゾルブ対象。
							interleavedPhase2Payload = phase2Payload;
						}
					}
				}
				else
				{
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, cullView);
					_meshletStats->AddCount(graph, *meshletScene, cullOutputs, cullOutputs.meshDispatchArgs,
						/*appendRange*/ false, /*swSplit*/ cullOutputs.swDispatchArgs.IsValid(), MeshletStats::Slot::MainPhase1);
					visBuffer = rasterize(cullOutputs, view.GetViewProj());
					if (occlusionClassify)
					{
						// 診断: 遮蔽なしで描いた VisBuffer の画素を持つスロットに印を付けて度数を数える(読み戻しは AddOcclusionProbeReadback)。
						_meshletCullPass->AddOcclusionClassifyPasses(graph, *meshletScene, cullOutputs, visBuffer.visBuffer, width, height);
					}
				}
				// このビューの全カリングの後: 使用 / 要求リストを読み戻しへ(相2 は要求を出さない)。
				if (meshStreamer != nullptr)
				{
					meshStreamer->EndFeedback(graph, cullView.streamingFeedback);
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
					// マテリアルの Exposure 段(MaterialObjectContext.md O4): 常駐の自動露出の状態 = 前フレームの確定値。
					// Manual の view・カメラカットは状態を使わず設定値(前の Auto の値・前のショットの値が残っている。ビュー定数と同じ判定)。
					VisBufferResolveExposure resolveExposure{};
					{
						const ExposureParams& exposureSettings{ PostProcessOf(view).Get<ExposureParams>() };
						const bool useState{ exposureSettings.mode != ExposureMode::Manual
							&& ctx.state.AutoExposureStateUsableFor(view.GetTemporalEpoch()) };
						resolveExposure.stateSrvPlusOne = useState ? _device.GetSrvIndex(ctx.state.autoExposure.exposure) + 1u : 0u;
						resolveExposure.manual = exposureSettings.ManualExposure();
					}
					if (legacyComposited)
					{
						// インターリーブ順: レガシーは相1 直後に描き済み。本体 VisBuffer は相1 + 相2 の合流済み。
						// レガシー判定のマスクは async の外(深度を読むのはグラフィックスキューだけ)。
						const RGTextureHandle legacyMask{ interleavedPreLegacyDepth.IsValid()
							? _visBufferResolvePass->AddLegacyMaskPass(graph, width, height, visBuffer.depth,
								interleavedPreLegacyDepth, interleavedPhase2Payload)
							: RGTextureHandle{} };
						const RenderGraph::AsyncComputeScope asyncScope{ graph, VisBufferResolveAsyncEnabled() };
						_visBufferResolvePass->AddResolvePasses(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.GetViewProj(), cullView.cameraPos,
							materialBuffer, view.GetTimeSeconds(), gbuffer, legacyMask,
							scene->GetTerrainFeature().SurfaceWrites(graph), // 地形の合成地表(今フレーム書き)への依存
							resolveExposure);
					}
					else
					{
						// **レガシー(非メッシュレット)描画をリゾルブより先に**置く: リゾルブの後ろにグラフィックスの
						// G-Buffer 書き込みが残らない = リゾルブを async compute にするとシャドウのラスタと重なる。
						// レガシーが勝った画素はリゾルブが除外する(ラスタ直後の深度と現在の深度の厳密比較)。
						// クリアはレガシー描画の Clear_Store が兼ねる(レガシー無しならここでクリア)。
						gbuffer = _visBufferResolvePass->CreateTargets(graph, width, height, visBuffer,
							/*clear*/ gbufferPackets.empty());
						RGTextureHandle legacyMask{};
						if (!gbufferPackets.empty())
						{
							const RGTextureHandle captured{ _visBufferResolvePass->AddCaptureDepthPass(
								graph, width, height, visBuffer.depth) };
							AddGBufferDrawPass(graph, gbuffer, gbufferPackets, /*clearTargets*/ true);
							// レガシー判定のマスクは async の外(深度を読むのはグラフィックスキューだけ)。
							legacyMask = _visBufferResolvePass->AddLegacyMaskPass(graph, width, height, visBuffer.depth, captured);
						}
						// r.VisBuffer.ResolveAsync: 分類 + バケット毎 dispatch を compute キューへ。重ねる相手(シャドウ)は
						// この後に宣言される(ShadowRenderer は AfterGBuffer 先頭。Decal/SSAO は G-Buffer を待つので後ろ)。
						const RenderGraph::AsyncComputeScope asyncScope{ graph, VisBufferResolveAsyncEnabled() };
						_visBufferResolvePass->AddResolvePasses(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.GetViewProj(), cullView.cameraPos,
							materialBuffer, view.GetTimeSeconds(), gbuffer, legacyMask,
							scene->GetTerrainFeature().SurfaceWrites(graph), // 地形の合成地表(今フレーム書き)への依存
							resolveExposure);
					}
					// 今フレームの最終深度(メッシュレット + レガシー)から Hi-Z を生成し履歴 cur へ書く。
					// 次フレームの相1 がこれを prev として引く。オクルーダにレガシーも含める。
					if (hzbCur.IsValid() && !historyHzbWritten)
					{
						_hzbPass->AddPassInto(graph, gbuffer.depth, width, height, hzbCur, hzbLevels);
					}
					// 今フレームの Hi-Z が書かれた後: インスタンスの箱を当てて、隠れているインスタンスのビットを作って読み戻す
					// (テクスチャストリーミングの見積もり用。Hi-Z が無いフレーム = r.VisBuffer.Occlusion 0 は積まない = 全部見えている扱い)。
					if (hzbCur.IsValid())
					{
						_instanceVisibilityPass->AddPasses(graph, *meshletScene, MeshletInstanceVisibilityInputs{ .hzb = hzbCur,
							.hzbWidth = HzbPass::HalfDimension(width), .hzbHeight = HzbPass::HalfDimension(height), .hzbMipCount = hzbLevels,
							.probeFlags = cullView.occlusionMinHzbTexels, .viewProj = unjitteredViewProj }, ctx.state, view.GetFrameIndex());
					}
					// occlusion 判定の集計ダンプ(occlusionDebug 時のみ。over-cull の原因特定用)。
					if (view.GetSettings().occlusionDebug != 0)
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
		AddRawDump(ctx, gbuffer, visBufferTexture, meshletCull, dumpCullView ? &*dumpCullView : nullptr);
	}

	void GBufferRenderer::AddRawDump(RenderFrame& ctx, const GBufferOutput& gbuffer, const RGTextureHandle visBuffer,
		const MeshletCullOutputs& cull, const MeshletCullViewParams* cullView)
	{
		// 別用途のミニビューでは要求を消費しない(下の判定)。消費するときだけ引き取る。
		String request{};
		{
			const std::lock_guard lock{ g_rawDumpRequestMutex };
			if (g_rawDumpRequest.empty()) { return; }
			if (ctx.view.GetSettings().viewMode != ViewMode::Lit || ctx.branch != RenderBranch::Main) { return; }
			request = std::move(g_rawDumpRequest);
			g_rawDumpRequest = String{};
		}
		if (_rawDump || !visBuffer.IsValid() || !cull.visibleList.IsValid() || !cull.counters.IsValid())
		{
			ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 要求を処理できません(前の保存が未完了、またはVisBufferがありません): {Name}", request.c_str());
			return;
		}
		bool validName{ request.Len() <= 80 };
		for (const char8_t c : request.ToView())
		{
			validName = validName && ((c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z')
				|| (c >= u8'0' && c <= u8'9') || c == u8'_' || c == u8'-');
		}
		if (!validName)
		{
			ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 識別名は80文字以内の英数字・_・-にしてください");
			return;
		}

		auto pending{ std::make_unique<RawDumpState>() };
		pending->frameIndex = ctx.frameIndex;
		pending->items = {{
			{ .name = u8"payload.bin", .format = "R32_UINT", .texture = visBuffer },
			{ .name = u8"depth.bin", .format = "D32_FLOAT", .texture = gbuffer.depth },
			{ .name = u8"baseColor.bin", .format = "B8G8R8A8_UNORM_SRGB", .texture = gbuffer.baseColor }, // RGB は sRGB で符号化した値(kGBufferBaseColorSrgb)
			{ .name = u8"normal.bin", .format = "R16G16_FLOAT", .texture = gbuffer.normal },
			{ .name = u8"visibleList.bin", .format = "UINT2", .buffer = cull.visibleList, .bytes = uint64_t{ cull.capacity } * 8 },
			{ .name = u8"counters.bin", .format = "UINT32", .buffer = cull.counters, .bytes = 32 }
		}};
		constexpr rhi::TextureFormat formats[]{ rhi::TextureFormat::R32_Uint, kGBufferDepthFormat,
			kGBufferBaseColorFormat, kGBufferNormalFormat };
		uint64_t totalBytes{ 0 };
		for (uint32_t i{ 0 }; i < pending->items.size(); ++i)
		{
			auto& item{ pending->items[i] };
			if (item.texture.IsValid())
			{
				item.layout = rhi::ComputeTextureUploadLayout(formats[i], ctx.width, ctx.height);
				item.bytes = item.layout.rowSizeInBytes * item.layout.numRows;
			}
			item.offset = totalBytes;
			const uint64_t allocationBytes{ item.texture.IsValid() ? item.layout.totalBytes : item.bytes };
			totalBytes += Math::AlignUp(allocationBytes, uint64_t{ rhi::TexturePlacementAlignment });
		}

		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const Path root{ PathOps::Combine(Paths::ProjectSavedDirectory(), u8"VisBufferRaw") };
		if (!files.MakeDirectoryTree(root.ToView()))
		{
			ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 保存先を作れません: {Path}", root.c_str());
			return;
		}
		// create_directory の「新規作成だけ true」を使い、別プロセスや既存結果のフォルダを再利用しない。
		for (uint32_t suffix{ 0 }; suffix < 10000; ++suffix)
		{
			const std::string name{ "dump_" + std::string{ reinterpret_cast<const char*>(request.c_str()) }
				+ "_f" + std::to_string(ctx.frameIndex) + "_" + std::to_string(suffix) };
			const Path candidate{ PathOps::Combine(root.ToView(), reinterpret_cast<const char8_t*>(name.c_str())) };
			std::error_code error{};
			if (std::filesystem::create_directory(std::filesystem::path{ std::u8string{ candidate.c_str() } }, error))
			{
				pending->directory = candidate;
				break;
			}
			if (error) { break; }
		}
		if (pending->directory.empty())
		{
			ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 新しい保存フォルダを予約できません: {Path}", root.c_str());
			return;
		}
		pending->readback = _device.CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"VisBufferRawReadback" });
		if (!pending->readback.IsValid())
		{
			ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 読み戻しバッファを作れません");
			return;
		}

		std::ostringstream json{};
		json.imbue(std::locale::classic());
		json << std::setprecision(std::numeric_limits<float>::max_digits10)
			<< "{\n\"schemaVersion\":1,\n\"frame\":" << ctx.frameIndex << ",\n\"viewFrame\":" << ctx.view.GetFrameIndex()
			<< ",\n\"timeSeconds\":" << ctx.view.GetTimeSeconds()
			<< ",\n\"requestName\":" << std::quoted(reinterpret_cast<const char*>(request.c_str()))
			<< ",\n\"width\":" << ctx.width << ",\n\"height\":" << ctx.height << ",\n\"capacity\":" << cull.capacity
			<< ",\n\"capturePoint\":\"afterGBufferResolveBeforeDecals\",\n\"viewMode\":\"Lit\","
			<< "\n\"rowPaddingRemoved\":true,\n\"byteOrder\":\"littleEndian\","
			<< "\n\"diagnosticChangesScheduling\":true,\n\"viewProjColumns\":[";
		for (int32_t column{ 0 }; column < 4; ++column)
		{
			const Vector4f v{ ctx.view.GetViewProj().GetColumn(column) };
			json << (column == 0 ? "[" : ",[") << v.GetX() << ',' << v.GetY() << ',' << v.GetZ() << ',' << v.GetW() << ']';
		}
		json << "],\n\"cvars\":{";
		constexpr const char8_t* cvarNames[]{ u8"r.VisBuffer.SwRaster", u8"r.VisBuffer.SwPixelThreshold",
			u8"r.VisBuffer.SwRaster.PartialTiles", u8"r.VisBuffer.SwRaster.SwFirst", u8"r.VisBuffer.SwRaster.Scanline",
			u8"r.VisBuffer.ResolveAsync", u8"r.VisBuffer.Occlusion", u8"r.ParallelRecording", u8"r.RenderGraph.WaitAtDependency",
			u8"r.AA", u8"r.SSAO.Quality", u8"r.Streaming.Enabled", u8"r.MeshStreaming.ForceAllResident" };
		for (uint32_t i{ 0 }; i < std::size(cvarNames); ++i)
		{
			const ICVar* variable{ ConsoleRegistry::Get().FindCVar(cvarNames[i]) };
			const String value{ variable != nullptr ? variable->GetValueString() : String{ u8"unavailable" } };
			json << (i == 0 ? "" : ",") << std::quoted(reinterpret_cast<const char*>(cvarNames[i])) << ':'
				<< std::quoted(reinterpret_cast<const char*>(value.c_str()));
		}
		json << "}";
		// LOD 選択のカメラ係数(MeshletCull.slang の ProjectClusterErrorPx と同じ入力。外で「返す誤差 px」を再計算するため)。
		if (cullView != nullptr)
		{
			json << ",\n\"lod\":{\"cameraPos\":[" << cullView->cameraPos.GetX() << ',' << cullView->cameraPos.GetY() << ',' << cullView->cameraPos.GetZ()
				<< "],\"viewForward\":[" << cullView->viewForward.GetX() << ',' << cullView->viewForward.GetY() << ',' << cullView->viewForward.GetZ()
				<< "],\"lodScale\":" << cullView->lodScale << ",\"lodPixelThreshold\":" << cullView->lodPixelThreshold
				<< ",\"orthoLod\":" << (cullView->orthoLod ? "true" : "false") << '}';
		}
		// メッシュレットのインスタンス表(MeshletInstanceGpu 80B × InstanceCount)・メッシュ表(MeshletMeshGpu 80B × MeshRecordCount)の CPU ミラーと、
		// メッシュ表の番号 → 資産の Guid(ファイル頭の 16 バイトと同じ並びの 16 進 32 桁。"-" = 実体が引けない)。
		if (ctx.meshletScene != nullptr && ctx.scene != nullptr)
		{
			const MeshletScene& scene{ *ctx.meshletScene };
			std::vector<std::byte> instances{};
			instances.resize(size_t{ scene.InstanceCount() } * sizeof(MeshletInstanceGpu));
			for (uint32_t slot{ 0 }; slot < scene.InstanceCount(); ++slot)
			{
				std::memcpy(instances.data() + size_t{ slot } * sizeof(MeshletInstanceGpu), &scene.InstanceRecordAt(slot), sizeof(MeshletInstanceGpu));
			}
			pending->cpuFiles.emplace_back(std::u8string{ u8"instances.bin" }, std::move(instances));
			std::vector<std::byte> meshes{};
			meshes.resize(size_t{ scene.MeshRecordCount() } * sizeof(MeshletMeshGpu));
			std::string assets{};
			const RenderMeshSystem& meshSystem{ ctx.scene->GetRenderMeshSystem() };
			for (uint32_t index{ 0 }; index < scene.MeshRecordCount(); ++index)
			{
				std::memcpy(meshes.data() + size_t{ index } * sizeof(MeshletMeshGpu), &scene.MeshRecord(index), sizeof(MeshletMeshGpu));
				const RenderAssetKey* const key{ meshSystem.FindKeyOf(scene.MeshRecordResource(index)) };
				assets += std::to_string(index) + ' ';
				if (key != nullptr)
				{
					unsigned char raw[sizeof(Guid)]{};
					std::memcpy(raw, &key->id, sizeof(raw));
					for (const unsigned char byte : raw)
					{
						char hex[4]{};
						std::snprintf(hex, sizeof(hex), "%02x", byte);
						assets += hex;
					}
					assets += ' ' + std::to_string(key->generation);
				}
				else { assets += "- 0"; }
				assets += ' ' + std::to_string(scene.MeshRecord(index).totalMeshletCount) + '\n';
			}
			pending->cpuFiles.emplace_back(std::u8string{ u8"meshRecords.bin" }, std::move(meshes));
			std::vector<std::byte> assetBytes{ reinterpret_cast<const std::byte*>(assets.data()), reinterpret_cast<const std::byte*>(assets.data() + assets.size()) };
			pending->cpuFiles.emplace_back(std::u8string{ u8"meshAssets.txt" }, std::move(assetBytes));
		}
		json << ",\n\"files\":[";
		for (uint32_t i{ 0 }; i < pending->items.size(); ++i)
		{
			const auto& item{ pending->items[i] };
			json << (i == 0 ? "" : ",") << "{\"name\":" << std::quoted(reinterpret_cast<const char*>(item.name))
				<< ",\"format\":" << std::quoted(item.format) << ",\"bytes\":" << item.bytes << '}';
		}
		for (const auto& [name, bytes] : pending->cpuFiles)
		{
			json << ",{\"name\":" << std::quoted(reinterpret_cast<const char*>(name.c_str())) << ",\"format\":\"cpu\",\"bytes\":" << bytes.size() << '}';
		}
		json << "]\n}\n";
		pending->metadata = json.str();

		RenderGraph& graph{ ctx.graph };
		const RGBufferHandle readback{ graph.ImportBuffer(u8"VisBufferRawReadback", pending->readback,
			rhi::BufferDesc{ .sizeInBytes = totalBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData { std::array<RGBufferReadAccess, 6> buffers{}; };
		RawDumpState* const state{ pending.get() };
		// 診断コピーは graphics。async resolve をここで待つので、診断無しの画像も併せて比較すること。
		const RenderGraph::AsyncComputeScope scope{ graph, false };
		graph.AddComputePass<CopyData>(u8"VisBufferRawCopy",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				for (uint32_t i{ 0 }; i < state->items.size(); ++i)
				{
					const auto& item{ state->items[i] };
					if (item.texture.IsValid()) { (void)builder.Read(graph.CreateSRV(item.texture), rhi::PipelineAccess::CopySrc); }
					else { data.buffers[i] = builder.Read(item.buffer, rhi::PipelineAccess::CopySrc); }
				}
				(void)builder.Write(readback, rhi::PipelineAccess::CopyDst);
			},
			[state](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& commandContext)
			{
				for (uint32_t i{ 0 }; i < state->items.size(); ++i)
				{
					const auto& item{ state->items[i] };
					if (item.texture.IsValid())
					{
						commandContext.CopyTextureToBuffer(state->readback, item.offset, registry.GetTexture(item.texture), 0, 0);
					}
					else { commandContext.CopyBuffer(state->readback, item.offset, registry.GetBuffer(data.buffers[i]), 0, item.bytes); }
				}
				state->recorded = true;
			});
		ZEN_LOG(LogVisBuffer, Info, u8"[VisBufferRaw] frame={Frame} {Width}x{Height} の読み戻しを要求しました: {Path}",
			ctx.frameIndex, ctx.width, ctx.height, pending->directory.c_str());
		_rawDump = std::move(pending);
	}

	void GBufferRenderer::ConsumeRawDump(const uint64_t frameIndex)
	{
		if (!_rawDump || frameIndex < _rawDump->frameIndex + rhi::MaxFramesInFlight) { return; }
		// device の BeginFrame が MaxFramesInFlight 前の graphics 完了を待機済み。コピーも同じキューにある。
		const auto* data{ static_cast<const std::byte*>(_device.GetMappedAddress(_rawDump->readback)) };
		bool success{ _rawDump->recorded && data != nullptr };
		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		for (const auto& item : _rawDump->items)
		{
			if (!success) { break; }
			const Path path{ PathOps::Combine(_rawDump->directory.ToView(), item.name) };
			const std::unique_ptr<IFileHandle> file{ files.OpenWrite(path.ToView()) };
			success = file != nullptr;
			if (success && item.texture.IsValid())
			{
				for (uint32_t row{ 0 }; success && row < item.layout.numRows; ++row)
				{
					success = file->Write(Span<const std::byte>{ data + item.offset + uint64_t{ row } * item.layout.rowPitchInBytes,
						static_cast<size_t>(item.layout.rowSizeInBytes) });
				}
			}
			else if (success) { success = file->Write(Span<const std::byte>{ data + item.offset, static_cast<size_t>(item.bytes) }); }
			if (file != nullptr) { success = file->Flush() && success; }
		}
		for (const auto& [name, bytes] : _rawDump->cpuFiles)
		{
			if (!success) { break; }
			const Path path{ PathOps::Combine(_rawDump->directory.ToView(), name.c_str()) };
			const std::unique_ptr<IFileHandle> file{ files.OpenWrite(path.ToView()) };
			success = file != nullptr && file->Write(Span<const std::byte>{ bytes.data(), bytes.size() });
			if (file != nullptr) { success = file->Flush() && success; }
		}
		// metadata は全binの保存成功後にだけ作る。不完全なフォルダを成功した採取として扱わせない。
		if (success)
		{
			const Path path{ PathOps::Combine(_rawDump->directory.ToView(), u8"metadata.json") };
			const std::unique_ptr<IFileHandle> file{ files.OpenWrite(path.ToView()) };
			success = file != nullptr && file->Write(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(_rawDump->metadata.data()), _rawDump->metadata.size() });
			if (file != nullptr) { success = file->Flush() && success; }
		}
		if (success) { ZEN_LOG(LogVisBuffer, Info, u8"[VisBufferRaw] 保存しました: {Path}", _rawDump->directory.c_str()); }
		else { ZEN_LOG(LogVisBuffer, Error, u8"[VisBufferRaw] 保存に失敗しました: {Path}", _rawDump->directory.c_str()); }
		_device.DestroyBuffer(_rawDump->readback);
		_rawDump.reset();
	}

	void GBufferRenderer::AddOcclusionProbeReadback(RenderGraph& graph, const MeshletCullOutputs& cullOutputs, ViewState& state)
	{
		if (!cullOutputs.occlusionProbe.IsValid())
		{
			return;
		}
		constexpr uint32_t kSlots{ 4 };
		constexpr uint32_t kBytes{ kMeshletOcclusionProbeBytes };
		ViewState::OcclusionProbeState& probeState{ state.occlusionProbe };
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
			// 診断(viewport.occlusiondebug 2。MeshletCookQuality.md §31): 分類の度数(MeshletCull.slang の kClsHistoBase 以降)。
			// 区分 = bit0 球で隠れる / bit1 球・細かい mip / bit2 頂点の矩形 / bit3 頂点の矩形・細かい mip / bit4 頂点の AABB /
			// bit5 判定しない / bit6 マスク / bit7 画素を持つ。インスタンスの区分 = bit0 今の判定で残る / bit1 画素 / bit2 頂点・細かい mip で残る /
			// bit3 インスタンスの球で隠れる / bit4 インスタンスの AABB で隠れる / bit5 頂点・今の mip で残る。30 フレームおき。
			const uint32_t* histo{ u + 256 / 4 };
			const uint32_t* instanceHisto{ u + 2304 / 4 };
			const uint32_t* misc{ u + 2560 / 4 };
			bool anyClass{ false };
			for (uint32_t bin = 0; bin < 256 && !anyClass; ++bin) { anyClass = histo[bin * 2] != 0; }
			if (anyClass && probeState.frame % 30 == 0)
			{
				ZEN_LOG(LogVisBuffer, Info, u8"[OcclusionClass] frame={Frame} noVertexClusters={NoVertex} noVertexTriangles={NoVertexTris} "
					u8"pixelButAllBackfacing={PixBack} pixelButNoPixelCenter={PixNoCenter}",
					probeState.frame, misc[0], misc[1], misc[2], misc[3]);
				const uint32_t* residual{ u + 2576 / 4 }; // kClsResidualBase: bit0 全部裏向き / bit1 画素中心なし / bit2 マスク / bit3 両面
				const uint32_t* combo{ u + 2720 / 4 }; // kClsComboBase: ProbeTexels 4 の組み合わせで残る数
				ZEN_LOG(LogVisBuffer, Info,
					u8"[OcclusionClass] p4 sphere={C0}/{T0} sphereAabb={C1}/{T1} sphereVertex={C2}/{T2} aabbOnly={C3}/{T3}",
					combo[0], combo[1], combo[2], combo[3], combo[4], combo[5], combo[6], combo[7]);
				for (uint32_t bin = 0; bin < 16; ++bin)
				{
					if (residual[bin * 2] != 0)
					{
						ZEN_LOG(LogVisBuffer, Info, u8"[OcclusionClass] residualBin={Bin} clusters={Clusters} triangles={Triangles}",
							bin, residual[bin * 2], residual[bin * 2 + 1]);
					}
				}
				for (uint32_t bin = 0; bin < 256; ++bin)
				{
					if (histo[bin * 2] != 0)
					{
						ZEN_LOG(LogVisBuffer, Info, u8"[OcclusionClass] bin={Bin} clusters={Clusters} triangles={Triangles}",
							bin, histo[bin * 2], histo[bin * 2 + 1]);
					}
				}
				for (uint32_t bin = 0; bin < 64; ++bin)
				{
					if (instanceHisto[bin] != 0)
					{
						ZEN_LOG(LogVisBuffer, Info, u8"[OcclusionClass] instanceBin={Bin} instances={Instances}", bin, instanceHisto[bin]);
					}
				}
			}
		}
		++probeState.frame;
	}

}
