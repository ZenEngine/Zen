#include "SsrPass.h"
#include "SsrBlueNoiseTable.h"
#include <cstring>
#include "../VisBuffer/MeshletCullPass.h" // CameraPositionFromWorldToView
#include "../Common/SpdPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>

// パス定数(b2)の生成ミラー。
#include <Passes/Ssr.CsSsrTrace.g.h>
#include <Passes/SsrDenoise.CsSsrDenoiseReproject.g.h>

namespace zen
{
	namespace ssrgen = generated::targets::windows_dx12;

	namespace
	{
		// チューニング CVar(有効/無効の r.SSR は RenderPipeline 側 = パス群を積むか自体のゲート)。
		static CVarInt GCVarSsrStochastic(u8"r.SSR.Stochastic", 1,
			u8"SSR のレイ生成: 0=ミラー(決定的・デバッグ用) 1=GGX VNDF(ラフネス対応)");
		static CVarFloat GCVarSsrThickness(u8"r.SSR.Thickness", 0.5f,
			u8"SSR ヒット許容厚み(view 空間 m)。薄いと隙間から素通り、厚いと縁が伸びる");
		static CVarFloat GCVarSsrMaxRoughness(u8"r.SSR.MaxRoughness", 0.6f,
			u8"SSR を試みる最大ラフネス(以遠はローカルプローブ/スカイ層に任せる)");
		static CVarInt GCVarSsrMaxSteps(u8"r.SSR.MaxSteps", 64,
			u8"Hi-Z 走査の反復上限(大=遠くまで追うが重い)");
		// SSR の費用の大半はトレースの**本数**(1080p の Sponza で全画素 0.93ms。歩数を 64→16 にしてもほぼ変わらない)。
		// 粗い面は 2×2 で 1 本を共有し(ローブが広く resolve が近傍を再利用するので見た目は変わらない)、鏡に近い面だけ全画素で飛ばす。
		static CVarFloat GCVarSsrQuadShareRoughness(u8"r.SSR.QuadShareRoughness", 0.25f,
			u8"この粗さ以上で 2×2 画素が同じ平面ならレイ 1 本を共有する(> 1 = 共有しない = 全画素トレース)");
		// denoiser(RenderPipeline.md §2-1-m。SsrDenoise.slang = FidelityFX SDK の反射 denoiser の構成を Slang へ移したもの)。既定 0 = 従来の resolve + temporal
		// (2026-11-09 時点。SSR 項の画と時間の A/B の後に既定化を判断)。
		static CVarInt GCVarSsrDenoiser(u8"r.SSR.Denoiser", 0,
			u8"SSR の後段: 0=従来(近傍 9 タップの resolve + 0.9 蓄積のテンポラル。既定) 1=再投影 → 空間フィルタ → テンポラルの denoiser(分散・標本数・履歴の法線/深度を持つ)");
		static CVarFloat GCVarSsrDenoiserStability(u8"r.SSR.Denoiser.TemporalStability", 0.7f,
			u8"denoiser の履歴のクリップ幅の係数(大 = 雑音が減るが残像が出やすい。0.7 = 参照実装の既定)");
		static CVarInt GCVarSsrDenoiserMaxSamples(u8"r.SSR.Denoiser.MaxSamples", 32,
			u8"denoiser の標本数の上限(粗さで 1 − exp(−100 r) 倍。下限 8。32 = 参照実装の既定)");
		// denoiser の分類(参照実装の classify_tiles): 2×2 に samplesPerQuad 本(平面の判定なし)+ 前フレームの分散が閾値を超えた画素に 1 本。
		static CVarInt GCVarSsrDenoiserSamplesPerQuad(u8"r.SSR.Denoiser.SamplesPerQuad", 1,
			u8"denoiser 時の 2×2 あたりのレイ数(1 / 2 / 4。鏡面は常に全画素。1 = 参照実装の既定)");
		static CVarFloat GCVarSsrDenoiserVarianceThreshold(u8"r.SSR.Denoiser.VarianceThreshold", 0.0f,
			u8"denoiser 時、前フレームの分散がこの値より大きい画素は共有せず自分のレイを飛ばす(0 = 分散のある画素は全部。負 = 無効)");
		// 粗い面の走査を粗く(§2-1-n ②): この粗さ以上は歩数の上限を半分(下限 8)。> 1 = 無効。
		// 既定 0.5: 0.3 だと SSR 項の壁(粗い面)の平均が 34 → 20 に落ちる(映り込みの形がまだ分かる帯)。0.5 なら 34 → 32 で Trace −0.03ms。
		static CVarFloat GCVarSsrRoughTraceRoughness(u8"r.SSR.RoughTraceRoughness", 0.5f,
			u8"SSR の走査: この粗さ以上のレイは歩数の上限を半分にする(> 1 = 無効。resolve / denoiser が均す前提)");
		// wave の残存レイ数による打ち切り(FFX SSSR の min_traversal_occupancy。§2-1-n)。0 = 無効。鏡面のレイは対象外。
		// 既定 0: 4(参照実装の既定)は c01 で Trace −0.08ms だが、分類がレイ一覧を wave 単位の atomic で詰めるので一覧の並び = wave の組が
		// 実行ごとに変わり、打ち切られるレイが変わって**非決定的**になる(同じ設定で 2 回撮ると lit の 8% が不一致。RenderCheck の決定性に反する)。
		// 一覧の詰め方を決定的(prefix sum)にすれば 4 に戻せる(2026-11-09)。
		static CVarInt GCVarSsrMinTraversalOccupancy(u8"r.SSR.MinTraversalOccupancy", 0,
			u8"SSR の走査: wave でまだ歩いているレイがこの数以下になったら残りをミスにする(0 = 無効・既定。参照実装は 4 だがレイ一覧の並びが非決定的なので画が毎回変わる。鏡面は対象外)");
		// レイ生成の乱数(§2-1-n): 1 = FFX SSSR のブルーノイズ(画素ごとの基底値を黄金比でフレームごとに回す。時間方向の収束が速い) 0 = IGN。
		static CVarInt GCVarSsrBlueNoise(u8"r.SSR.BlueNoise", 1,
			u8"SSR のレイ生成の乱数: 1=ブルーノイズ(既定。FFX SSSR の表) 0=Interleaved Gradient Noise");
		// 鏡面以外の最詳細 mip(§2-1-n ③。FFX の most_detailed_mip)。既定 0: 1(FFX の既定 = 半解像度で止める)は c01 で Trace −0.065ms だが、
		// 止めた位置の法線を全解像度の 1 テクセルから読むため輪郭で別の面を拾い、背面棄却 20 → 45%・水面の SSR 項 −8%(2026-11-09 の計測)。
		static CVarInt GCVarSsrMostDetailedMip(u8"r.SSR.MostDetailedMip", 0,
			u8"SSR の走査で鏡面以外のレイが止まる最詳細 mip: 0=フル解像度の深度(既定) 1=Hi-Z の mip 0(半解像度。参照実装の既定。輪郭で背面棄却が増える)");
		// 厚みの信頼度(§2-1-n ④。FFX の ValidateHit の柔らかい厚み。Zen は厚みの半分までは 1)。
		static CVarInt GCVarSsrThicknessFade(u8"r.SSR.ThicknessFade", 1,
			u8"SSR のヒットの信頼度: 1=面の奥へ厚みの半分を超えて入った所から 0 へ落とす(既定) 0=厚みの中は 1(二値)");
		// 切り分け用(時間の内訳。画は壊れる。RenderPipeline.md §2-1-n)。
		static CVarInt GCVarSsrTraceAblation(u8"r.SSR.Debug.TraceAblation", 0,
			u8"切り分け用の旗の和(0 = 通常): 1=走査せず全部ミス 4=ヒット後の交点色/法線の取得を省く "
			u8"16=反復数の統計を SSR 項へ(viewmode 27: r=0.25×反復/上限 g=0.25 b=0.25×ヒット) 32=終わり方(r=画面外 b=歩数上限) "
			u8"128=終わり方(r=面の裏 b=wave 残存) 256=ヒット後(r=背面棄却 b=前フレーム色なし) 512=壁(|N.y|<0.5)のレイを除く 2048=床/水面のレイを除く "
			u8"1024=背面棄却の切り分け(r=幾何法線なら表 b=交点まで<4px) 4096=発射側(r=発射方向が幾何法線の下 b=背面棄却かつ下) "
			u8"8192=深度読み出し/128(r)と反復/128(b) 16384=画面外レイの反復/64(r)と画面外(b) 32768=実発射レイ数(r=0.25/(1+コピー数))");


		// 共有するときの発射元(2×2 内)の巡回。4 フレームで全画素を 1 回ずつ発射元にする(対角を先に)。
		constexpr uint32_t kQuadOffsets[4][2]{ { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };

		/** SSR の定数のうち、トレース以外(resolve / temporal)も使う共通部。 */
		[[nodiscard]] ssrgen::gSsrCB MakeBaseConstants(const RenderView& view, const uint32_t width, const uint32_t height,
			const float maxRoughness)
		{
			ssrgen::gSsrCB base{};
			base.viewProj = view.GetViewProj();
			base.invViewProj = view.GetViewProj().InverseFast();
			base.invViewProjUnjittered = view.GetUnjitteredViewProj().InverseFast(); // prevViewProj との再投影組
			base.prevViewProj = view.GetPrevViewProj();
			base.cameraPos = CameraPositionFromWorldToView(view.GetWorldToView());
			base.nearPlane = view.GetNearPlane();
			base.width = width;
			base.height = height;
			base.frameIndex = static_cast<uint32_t>(view.GetFrameIndex() % 64);
			base.stochastic = GCVarSsrStochastic.Get() != 0 ? 1u : 0u;
			base.maxRoughness = maxRoughness;
			base.velocitySrv = rhi::InvalidBindlessIndex; // 読むパス(trace / temporal)だけが有効 index を入れる(ゼロ初期化は有効 index 0)
			return base;
		}

		[[nodiscard]] rhi::BufferDesc RawBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	SsrPass::~SsrPass()
	{
		if (_blueNoise.IsValid()) { _device.DestroyBuffer(_blueNoise); }
		if (_blueNoiseStaging.IsValid()) { _device.DestroyBuffer(_blueNoiseStaging); }
	}

	SsrPass::SsrPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _hzb{ device, shaders, psoCache }
	{
		// ブルーノイズの表(CPU の定数)を GPU へ。GPU 側は初回の AddPasses で写す(ステージングは Upload ヒープに置いたまま)。
		{
			const Span<const uint8_t> table{ SsrBlueNoiseTable() };
			rhi::BufferDesc desc{};
			desc.sizeInBytes = table.size();
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"SsrBlueNoise";
			_blueNoise = _device.CreateBuffer(desc);
			rhi::BufferDesc stagingDesc{};
			stagingDesc.sizeInBytes = table.size();
			stagingDesc.usage = rhi::BufferUsage::CopySrc;
			stagingDesc.memory = rhi::MemoryAccess::Upload;
			stagingDesc.debugName = u8"SsrBlueNoiseStaging";
			_blueNoiseStaging = _device.CreateBuffer(stagingDesc);
			std::memcpy(_device.GetMappedAddress(_blueNoiseStaging), table.data(), table.size());
		}
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.Ssr", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_clearRaysPipeline = makeComputePipeline("CsSsrClearRays", u8"SsrClearRaysPipeline");
		_classifyPipeline = makeComputePipeline("CsSsrClassify", u8"SsrClassifyPipeline");
		_buildRayArgsPipeline = makeComputePipeline("CsSsrBuildRayArgs", u8"SsrBuildRayArgsPipeline");
		_tracePipeline = makeComputePipeline("CsSsrTrace", u8"SsrTracePipeline");
		_resolvePipeline = makeComputePipeline("CsSsrResolve", u8"SsrResolvePipeline");
		_temporalPipeline = makeComputePipeline("CsSsrTemporal", u8"SsrTemporalPipeline");
		_copyColorPipeline = makeComputePipeline("CsSsrCopyColor", u8"SsrCopyColorPipeline");
		const auto makeDenoisePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.SsrDenoise", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_denoiseReprojectPipeline = makeDenoisePipeline("CsSsrDenoiseReproject", u8"SsrDenoiseReprojectPipeline");
		_denoisePrefilterPipeline = makeDenoisePipeline("CsSsrDenoisePrefilter", u8"SsrDenoisePrefilterPipeline");
		_denoiseResolveTemporalPipeline = makeDenoisePipeline("CsSsrDenoiseResolveTemporal", u8"SsrDenoiseResolveTemporalPipeline");
	}

	SsrPass::FrameOutput SsrPass::AddPasses(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const uint32_t width, const uint32_t height,
		HistoryTexture& colorHistory, HistoryTexture& ssrHistory, const SsrDenoiserHistories& denoiser)
	{
		FrameOutput output{};
		// 色履歴(前フレーム最終 HDR)。cur はフレーム末の AddSceneColorCapture が必ず書く契約。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		colorDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		output.colorHistory = colorHistory.Import(graph, colorDesc, view.GetHistoryKey());
		const HistoryTextureHandles& frameColorHistory{ output.colorHistory };

		if (!frameColorHistory.valid)
		{
			return output; // 前フレーム色が無い(初回/リサイズ)= 今フレームは SSR なし(term は無効のまま)
		}

		// ---- 定数の共通部(SRV/UAV index は execute で確定)。 ----
		ssrgen::gSsrCB base{ MakeBaseConstants(view, width, height, GCVarSsrMaxRoughness.Get()) };
		base.hzbWidth = HzbPass::HalfDimension(width);
		base.hzbHeight = HzbPass::HalfDimension(height);
		base.hzbMipCount = HzbPass::ComputeLevelCount(width, height);
		base.thickness = (std::max)(GCVarSsrThickness.Get(), 0.01f);
		base.maxSteps = static_cast<uint32_t>(std::clamp(GCVarSsrMaxSteps.Get(), 8, 256));
		base.quadShareRoughness = GCVarSsrQuadShareRoughness.Get();
		const uint32_t* quadOffset{ kQuadOffsets[view.GetFrameIndex() % 4] };
		base.quadOffsetX = quadOffset[0];
		base.quadOffsetY = quadOffset[1];
		base.traceAblation = static_cast<uint32_t>((std::max)(GCVarSsrTraceAblation.Get(), 0));
		base.roughTraceRoughness = GCVarSsrRoughTraceRoughness.Get();
		base.minTraversalOccupancy = static_cast<uint32_t>((std::max)(GCVarSsrMinTraversalOccupancy.Get(), 0));
		base.mostDetailedMip = GCVarSsrMostDetailedMip.Get() != 0 ? 1u : 0u;
		base.thicknessFade = GCVarSsrThicknessFade.Get() != 0 ? 1u : 0u;
		base.blueNoiseSrv = rhi::InvalidBindlessIndex;

		// ---- ブルーノイズの表(初回だけ GPU へ写す。以後は SRV 読み)。 ----
		const bool useBlueNoise{ GCVarSsrBlueNoise.Get() != 0 && _blueNoise.IsValid() };
		RGBufferHandle blueNoise{};
		if (useBlueNoise)
		{
			blueNoise = graph.ImportBuffer(u8"SsrBlueNoise", _blueNoise, _device.GetBufferDesc(_blueNoise), _blueNoiseAccess, rhi::PipelineAccess::SrvCompute);
			_blueNoiseAccess = rhi::PipelineAccess::SrvCompute;
			if (!_blueNoiseUploaded)
			{
				_blueNoiseUploaded = true;
				struct UploadPassData final
				{
					RGBufferWriteAccess dst{};
				};
				(void)graph.AddComputePass<UploadPassData>(u8"SsrBlueNoiseUpload",
					[&](ComputePassBuilder& builder, UploadPassData& data)
					{
						data.dst = builder.Write(blueNoise, rhi::PipelineAccess::CopyDst);
					},
					[staging = _blueNoiseStaging, bytes = SsrBlueNoiseTable().size()](
						const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(registry.GetBuffer(data.dst), 0, staging, 0, bytes);
					});
			}
		}
		base.varianceSrv = rhi::InvalidBindlessIndex;
		base.tileFlagsUav = rhi::InvalidBindlessIndex;
		base.tileListUav = rhi::InvalidBindlessIndex;
		base.tileArgsUav = rhi::InvalidBindlessIndex;

		// ---- denoiser(r.SSR.Denoiser 1)の履歴とタイル資源。分類が前フレームの分散を読むのでここで import する。 ----
		const bool useDenoiser{ GCVarSsrDenoiser.Get() != 0 && denoiser.Complete() };
		DenoiserFrame denoiserFrame{};
		const uint32_t tilesX{ (width + 7) / 8 };
		const uint32_t tilesY{ (height + 7) / 8 };
		if (useDenoiser)
		{
			const auto makeHistoryDesc = [&](const rhi::TextureFormat format) -> rhi::TextureDesc
			{
				rhi::TextureDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = format;
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				return desc;
			};
			// term と分散 / 法線 / 深度は同じ key で import する(初回・リサイズ・無効化は 4 つとも同時)。
			denoiserFrame.term = ssrHistory.Import(graph, makeHistoryDesc(rhi::TextureFormat::R16G16B16A16_Float), view.GetHistoryKey());
			denoiserFrame.moments = denoiser.moments->Import(graph, makeHistoryDesc(rhi::TextureFormat::R16G16_Float), view.GetHistoryKey());
			denoiserFrame.surface = denoiser.surface->Import(graph, makeHistoryDesc(rhi::TextureFormat::R16G16B16A16_Float), view.GetHistoryKey());
			denoiserFrame.depth = denoiser.depth->Import(graph, makeHistoryDesc(rhi::TextureFormat::R32_Float), view.GetHistoryKey());
			denoiserFrame.historyValid = denoiserFrame.term.valid && denoiserFrame.moments.valid && denoiserFrame.surface.valid && denoiserFrame.depth.valid;
			rhi::TextureDesc flagsDesc{};
			flagsDesc.width = tilesX;
			flagsDesc.height = tilesY;
			flagsDesc.format = rhi::TextureFormat::R8_Uint;
			flagsDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			denoiserFrame.tileFlags = graph.CreateTexture(u8"SsrDenoiseTileFlags", flagsDesc);
			denoiserFrame.tileList = graph.CreateBuffer(u8"SsrDenoiseTileList",
				RawBufferDesc(static_cast<uint64_t>(tilesX) * tilesY * 4, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource));
			denoiserFrame.tileArgs = graph.CreateBuffer(u8"SsrDenoiseTileArgs",
				RawBufferDesc(16, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::Indirect));
			base.denoiserClassify = 1u;
			base.samplesPerQuad = static_cast<uint32_t>(std::clamp(GCVarSsrDenoiserSamplesPerQuad.Get(), 1, 4));
			base.samplesPerQuad = base.samplesPerQuad == 3u ? 4u : base.samplesPerQuad;
			base.varianceThreshold = GCVarSsrDenoiserVarianceThreshold.Get();
		}

		// ---- Hi-Z(Max 縮小 = reverse-Z のタイル最近面。SSR 専用のトランジェント)。 ----
		rhi::TextureDesc hzbDesc{};
		hzbDesc.width = base.hzbWidth;
		hzbDesc.height = base.hzbHeight;
		hzbDesc.format = rhi::TextureFormat::R32_Float;
		hzbDesc.numMipLevels = static_cast<uint8_t>(base.hzbMipCount);
		hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle hzb{ graph.CreateTexture(u8"SsrHzb", hzbDesc) };
		_hzb.AddPassInto(graph, inputs.depth, width, height, hzb,
			static_cast<uint16_t>(base.hzbMipCount), SpdReduction::Max);

		const auto makeTermDesc = [&]() -> rhi::TextureDesc
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		};
		// ヒットレコード 2 枚: {交点の色, 信頼度}(fp16)と {交点の world, pdf}。交点の world は **fp32** で持つ
		// (fp16 の位置は遠景で数 cm〜数十 cm 丸まり、resolve の重み = 交点への方向が画素ごとにぶれて火花状のノイズになる)。
		const RGTextureHandle intersect{ graph.CreateTexture(u8"SsrHitColor", makeTermDesc()) };
		rhi::TextureDesc hitWorldDesc{ makeTermDesc() };
		hitWorldDesc.format = rhi::TextureFormat::R32G32B32A32_Float;
		const RGTextureHandle hitWorld{ graph.CreateTexture(u8"SsrHitWorld", hitWorldDesc) };
		// ---- 0. 分類: 2×2 ごとにトレースするレイを一覧へ積む(要らない画素のレコードは空にする)。 ----
		// 一覧は最悪 1 画素 1 本。{レイ数, グループ数 X, Y, 1} の後ろ 3 語がそのまま DispatchIndirect の引数。
		const RGBufferHandle rayList{ graph.CreateBuffer(u8"SsrRayList",
			RawBufferDesc(static_cast<uint64_t>(width) * height * 4, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource)) };
		const RGBufferHandle rayArgs{ graph.CreateBuffer(u8"SsrRayArgs",
			RawBufferDesc(16, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::Indirect
				| rhi::BufferUsage::CopySrc)) };
		output.rayArgs = rayArgs;
		struct RayArgsPassData
		{
			RGBufferWriteAccess rayArgs{};
			RGBufferWriteAccess tileArgs{}; // denoiser のタイル数(使うときだけ)
		};
		(void)graph.AddComputePass<RayArgsPassData>(u8"SsrClearRays",
			[&](ComputePassBuilder& builder, RayArgsPassData& data)
			{
				data.rayArgs = builder.Write(rayArgs, rhi::PipelineAccess::UavCompute);
				if (useDenoiser)
				{
					data.tileArgs = builder.Write(denoiserFrame.tileArgs, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _clearRaysPipeline, base, useDenoiser](
				const RenderGraphRegistry& registry, const RayArgsPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				constants.tileArgsUav = useDenoiser ? registry.GetUavIndex(data.tileArgs) : rhi::InvalidBindlessIndex;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		struct ClassifyPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV variance{}; // denoiser: 前フレームの {分散, 標本数}(履歴が有効なとき)
			RGTextureUAV intersect{};
			RGTextureUAV tileFlags{};
			RGBufferWriteAccess rayList{};
			RGBufferWriteAccess rayArgs{};
			RGBufferWriteAccess tileList{};
			RGBufferWriteAccess tileArgs{};
		};
		const uint32_t quadGroupsX{ ((width + 1) / 2 + 7) / 8 };
		const uint32_t quadGroupsY{ ((height + 1) / 2 + 7) / 8 };
		const bool classifyReadsVariance{ useDenoiser && denoiserFrame.historyValid };
		(void)graph.AddComputePass<ClassifyPassData>(u8"SsrClassify",
			[&](ComputePassBuilder& builder, ClassifyPassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.intersect = builder.Write(graph.CreateUAV(intersect));
				data.rayList = builder.Write(rayList, rhi::PipelineAccess::UavCompute);
				data.rayArgs = builder.ReadWrite(rayArgs, rhi::PipelineAccess::UavCompute);
				if (useDenoiser)
				{
					if (classifyReadsVariance)
					{
						data.variance = builder.Read(graph.CreateSRV(denoiserFrame.moments.prev));
					}
					data.tileFlags = builder.Write(graph.CreateUAV(denoiserFrame.tileFlags));
					data.tileList = builder.Write(denoiserFrame.tileList, rhi::PipelineAccess::UavCompute);
					data.tileArgs = builder.ReadWrite(denoiserFrame.tileArgs, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _classifyPipeline, base, quadGroupsX, quadGroupsY, useDenoiser, classifyReadsVariance](
				const RenderGraphRegistry& registry, const ClassifyPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				constants.rayListUav = registry.GetUavIndex(data.rayList);
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				if (useDenoiser)
				{
					constants.varianceSrv = classifyReadsVariance ? registry.GetSrvIndex(data.variance) : rhi::InvalidBindlessIndex;
					constants.tileFlagsUav = registry.GetUavIndex(data.tileFlags);
					constants.tileListUav = registry.GetUavIndex(data.tileList);
					constants.tileArgsUav = registry.GetUavIndex(data.tileArgs);
				}
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(quadGroupsX, quadGroupsY, 1);
			});

		(void)graph.AddComputePass<RayArgsPassData>(u8"SsrBuildRayArgs",
			[&](ComputePassBuilder& builder, RayArgsPassData& data)
			{
				data.rayArgs = builder.ReadWrite(rayArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _buildRayArgsPipeline, base](
				const RenderGraphRegistry& registry, const RayArgsPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		// ---- 1. トレース(一覧のレイだけ・間接ディスパッチ。VNDF レイ + Hi-Z 走査)。 ----
		struct TracePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV hzb{};
			RGTextureUAV intersect{};
			RGTextureUAV hitWorld{};
			RGTextureSRV prevColor{};
			RGTextureSRV velocity{}; // 交点の前フレーム色の再投影(無効 = カメラ再投影のみ)
			RGBufferReadAccess rayList{};
			RGBufferReadAccess rayArgs{};
			RGBufferReadAccess blueNoise{};
		};
		(void)graph.AddComputePass<TracePassData>(u8"SsrTrace",
			[&](ComputePassBuilder& builder, TracePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.hzb = builder.Read(graph.CreateSRV(hzb));
				data.intersect = builder.ReadWrite(graph.CreateUAV(intersect)); // 部分更新(分類が空にした画素はそのまま)
				data.hitWorld = builder.ReadWrite(graph.CreateUAV(hitWorld));  // 部分更新(信頼度 0 の画素は読まれない)
				data.prevColor = builder.Read(graph.CreateSRV(frameColorHistory.prev));
				if (inputs.velocity.IsValid())
				{
					data.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
				}
				data.rayList = builder.Read(rayList, rhi::PipelineAccess::SrvCompute);
				data.rayArgs = builder.Read(rayArgs, rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::IndirectArgs);
				if (useBlueNoise)
				{
					data.blueNoise = builder.Read(blueNoise, rhi::PipelineAccess::SrvCompute);
				}
			},
			[device = &_device, pipeline = _tracePipeline, base, useBlueNoise](
				const RenderGraphRegistry& registry, const TracePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.blueNoiseSrv = useBlueNoise ? registry.GetSrvIndex(data.blueNoise) : rhi::InvalidBindlessIndex;
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				constants.hitWorldUav = registry.GetUavIndex(data.hitWorld);
				constants.prevColorSrv = registry.GetSrvIndex(data.prevColor);
				constants.velocitySrv = data.velocity.IsValid() ? registry.GetSrvIndex(data.velocity) : rhi::InvalidBindlessIndex;
				constants.rayListSrv = registry.GetSrvIndex(data.rayList);
				constants.rayArgsSrv = registry.GetSrvIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.rayArgs), 4); // 先頭語はレイ数・後ろ 3 語が引数
			});

		if (useDenoiser)
		{
			output.term = AddDenoiser(graph, view, inputs, intersect, hitWorld, width, height, denoiserFrame, base.maxRoughness);
			return output;
		}
		output.term = AddResolveAndTemporal(graph, view, inputs, intersect, hitWorld, width, height, ssrHistory, base.maxRoughness);
		return output;
	}

	RGTextureHandle SsrPass::AddDenoiser(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const RGTextureHandle intersect, const RGTextureHandle hitWorld,
		const uint32_t width, const uint32_t height, const DenoiserFrame& frame, const float maxRoughness)
	{
		ZEN_EXPECTS(frame.tileFlags.IsValid() && frame.tileList.IsValid() && frame.tileArgs.IsValid());
		namespace dnsgen = generated::targets::windows_dx12;
		const auto makeDesc = [&](const rhi::TextureFormat format, const uint32_t w, const uint32_t h) -> rhi::TextureDesc
		{
			rhi::TextureDesc desc{};
			desc.width = w;
			desc.height = h;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		};
		const uint32_t avgWidth{ (width + 7) / 8 };
		const uint32_t avgHeight{ (height + 7) / 8 };
		// 履歴は AddPasses が import 済み(分類が前フレームの分散を読むため)。
		const HistoryTextureHandles& term{ frame.term };
		const HistoryTextureHandles& moments{ frame.moments };
		const HistoryTextureHandles& surface{ frame.surface };
		const HistoryTextureHandles& depthHistory{ frame.depth };
		const bool historyValid{ frame.historyValid };
		// トランジェント。
		const RGTextureHandle reprojected{ graph.CreateTexture(u8"SsrDenoiseReprojected", makeDesc(rhi::TextureFormat::R16G16B16A16_Float, width, height)) };
		const RGTextureHandle momentsCur{ graph.CreateTexture(u8"SsrDenoiseMoments", makeDesc(rhi::TextureFormat::R16G16_Float, width, height)) };
		const RGTextureHandle avgRadiance{ graph.CreateTexture(u8"SsrDenoiseAverageRadiance", makeDesc(rhi::TextureFormat::R16G16B16A16_Float, avgWidth, avgHeight)) };
		const RGTextureHandle prefiltered{ graph.CreateTexture(u8"SsrDenoisePrefiltered", makeDesc(rhi::TextureFormat::R16G16B16A16_Float, width, height)) };
		const RGTextureHandle prefilteredMoments{ graph.CreateTexture(u8"SsrDenoisePrefilteredMoments", makeDesc(rhi::TextureFormat::R16G16_Float, width, height)) };

		dnsgen::gSsrDenoiseCB base{};
		base.invViewProjUnjittered = view.GetUnjitteredViewProj().InverseFast();
		base.prevViewProj = view.GetPrevViewProj();
		base.cameraPos = CameraPositionFromWorldToView(view.GetWorldToView());
		base.nearPlane = view.GetNearPlane();
		base.width = width;
		base.height = height;
		base.avgWidth = avgWidth;
		base.avgHeight = avgHeight;
		base.historyValid = historyValid ? 1u : 0u;
		base.roughnessThreshold = maxRoughness;
		base.temporalStability = std::clamp(GCVarSsrDenoiserStability.Get(), 0.0f, 1.0f);
		base.maxSamples = static_cast<uint32_t>(std::clamp(GCVarSsrDenoiserMaxSamples.Get(), 8, 256));
		base.velocitySrv = rhi::InvalidBindlessIndex;
		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };

		// ---- 1. 再投影(履歴の選択・分散・標本数・8×8 の平均)。タイル一覧の分だけ(DispatchIndirect)。 ----
		struct ReprojectData
		{
			RGTextureSRV depth{}, normal{}, rm{}, velocity{}, radiance{}, hitWorld{}, tileFlags{};
			RGTextureSRV historyRadiance{}, historyMoments{}, historySurface{}, historyDepth{};
			RGTextureUAV reprojected{}, moments{}, avgRadiance{};
			RGBufferReadAccess tileList{}, tileArgs{};
		};
		(void)graph.AddComputePass<ReprojectData>(u8"SsrDenoiseReproject",
			[&](ComputePassBuilder& builder, ReprojectData& data)
			{
				data.tileFlags = builder.Read(graph.CreateSRV(frame.tileFlags));
				data.tileList = builder.Read(frame.tileList, rhi::PipelineAccess::SrvCompute);
				data.tileArgs = builder.Read(frame.tileArgs, rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::IndirectArgs);
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				if (inputs.velocity.IsValid()) { data.velocity = builder.Read(graph.CreateSRV(inputs.velocity)); }
				data.radiance = builder.Read(graph.CreateSRV(intersect));
				data.hitWorld = builder.Read(graph.CreateSRV(hitWorld));
				if (historyValid)
				{
					data.historyRadiance = builder.Read(graph.CreateSRV(term.prev));
					data.historyMoments = builder.Read(graph.CreateSRV(moments.prev));
					data.historySurface = builder.Read(graph.CreateSRV(surface.prev));
					data.historyDepth = builder.Read(graph.CreateSRV(depthHistory.prev));
				}
				data.reprojected = builder.Write(graph.CreateUAV(reprojected));
				data.moments = builder.Write(graph.CreateUAV(momentsCur));
				data.avgRadiance = builder.Write(graph.CreateUAV(avgRadiance));
			},
			[device = &_device, pipeline = _denoiseReprojectPipeline, base, historyValid](
				const RenderGraphRegistry& registry, const ReprojectData& data, rhi::CommandContext& ctx)
			{
				dnsgen::gSsrDenoiseCB constants{ base };
				constants.tileFlagsSrv = registry.GetSrvIndex(data.tileFlags);
				constants.tileListSrv = registry.GetSrvIndex(data.tileList);
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.velocitySrv = data.velocity.IsValid() ? registry.GetSrvIndex(data.velocity) : rhi::InvalidBindlessIndex;
				constants.radianceSrv = registry.GetSrvIndex(data.radiance);
				constants.hitWorldSrv = registry.GetSrvIndex(data.hitWorld);
				constants.historyRadianceSrv = historyValid ? registry.GetSrvIndex(data.historyRadiance) : rhi::InvalidBindlessIndex;
				constants.historyMomentsSrv = historyValid ? registry.GetSrvIndex(data.historyMoments) : rhi::InvalidBindlessIndex;
				constants.historySurfaceSrv = historyValid ? registry.GetSrvIndex(data.historySurface) : rhi::InvalidBindlessIndex;
				constants.historyDepthSrv = historyValid ? registry.GetSrvIndex(data.historyDepth) : rhi::InvalidBindlessIndex;
				constants.reprojectedUav = registry.GetUavIndex(data.reprojected);
				constants.momentsUav = registry.GetUavIndex(data.moments);
				constants.avgRadianceUav = registry.GetUavIndex(data.avgRadiance);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.tileArgs), 0); // { タイル数, 1, 1 }
			});

		// ---- 2. 空間フィルタ(タイル一覧の分だけ)。 ----
		struct PrefilterData
		{
			RGTextureSRV depth{}, normal{}, rm{}, radiance{}, moments{}, avgRadiance{}, tileFlags{};
			RGTextureUAV prefiltered{}, prefilteredMoments{};
			RGBufferReadAccess tileList{}, tileArgs{};
		};
		(void)graph.AddComputePass<PrefilterData>(u8"SsrDenoisePrefilter",
			[&](ComputePassBuilder& builder, PrefilterData& data)
			{
				data.tileFlags = builder.Read(graph.CreateSRV(frame.tileFlags));
				data.tileList = builder.Read(frame.tileList, rhi::PipelineAccess::SrvCompute);
				data.tileArgs = builder.Read(frame.tileArgs, rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::IndirectArgs);
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.radiance = builder.Read(graph.CreateSRV(intersect));
				data.moments = builder.Read(graph.CreateSRV(momentsCur));
				data.avgRadiance = builder.Read(graph.CreateSRV(avgRadiance));
				data.prefiltered = builder.Write(graph.CreateUAV(prefiltered));
				data.prefilteredMoments = builder.Write(graph.CreateUAV(prefilteredMoments));
			},
			[device = &_device, pipeline = _denoisePrefilterPipeline, base](
				const RenderGraphRegistry& registry, const PrefilterData& data, rhi::CommandContext& ctx)
			{
				dnsgen::gSsrDenoiseCB constants{ base };
				constants.tileFlagsSrv = registry.GetSrvIndex(data.tileFlags);
				constants.tileListSrv = registry.GetSrvIndex(data.tileList);
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.radianceSrv = registry.GetSrvIndex(data.radiance);
				constants.momentsSrv = registry.GetSrvIndex(data.moments);
				constants.avgRadianceSrv = registry.GetSrvIndex(data.avgRadiance);
				constants.prefilteredUav = registry.GetUavIndex(data.prefiltered);
				constants.prefilteredMomentsUav = registry.GetUavIndex(data.prefilteredMoments);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.tileArgs), 0);
			});

		// ---- 3. テンポラル(出力 = term = 履歴 cur。次フレームの分散 / 法線 / 深度も書くので全画素で回る。対象外のタイルは 0)。 ----
		struct TemporalData
		{
			RGTextureSRV depth{}, normal{}, rm{}, prefiltered{}, prefilteredMoments{}, reprojected{}, avgRadiance{}, tileFlags{};
			RGTextureUAV output{}, outMoments{}, outSurface{}, outDepth{};
		};
		(void)graph.AddComputePass<TemporalData>(u8"SsrDenoiseResolveTemporal",
			[&](ComputePassBuilder& builder, TemporalData& data)
			{
				data.tileFlags = builder.Read(graph.CreateSRV(frame.tileFlags));
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.prefiltered = builder.Read(graph.CreateSRV(prefiltered));
				data.prefilteredMoments = builder.Read(graph.CreateSRV(prefilteredMoments));
				data.reprojected = builder.Read(graph.CreateSRV(reprojected));
				data.avgRadiance = builder.Read(graph.CreateSRV(avgRadiance));
				data.output = builder.Write(graph.CreateUAV(term.cur));
				data.outMoments = builder.Write(graph.CreateUAV(moments.cur));
				data.outSurface = builder.Write(graph.CreateUAV(surface.cur));
				data.outDepth = builder.Write(graph.CreateUAV(depthHistory.cur));
			},
			[device = &_device, pipeline = _denoiseResolveTemporalPipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const TemporalData& data, rhi::CommandContext& ctx)
			{
				dnsgen::gSsrDenoiseCB constants{ base };
				constants.tileFlagsSrv = registry.GetSrvIndex(data.tileFlags);
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.prefilteredSrv = registry.GetSrvIndex(data.prefiltered);
				constants.prefilteredMomentsSrv = registry.GetSrvIndex(data.prefilteredMoments);
				constants.reprojectedSrv = registry.GetSrvIndex(data.reprojected);
				constants.avgRadianceSrv = registry.GetSrvIndex(data.avgRadiance);
				constants.outputUav = registry.GetUavIndex(data.output);
				constants.outMomentsUav = registry.GetUavIndex(data.outMoments);
				constants.outSurfaceUav = registry.GetUavIndex(data.outSurface);
				constants.outDepthUav = registry.GetUavIndex(data.outDepth);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});
		return term.cur;
	}

	RGTextureHandle SsrPass::AddResolveAndTemporal(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const RGTextureHandle intersect, const RGTextureHandle hitWorld,
		const uint32_t width, const uint32_t height, HistoryTexture& history, const float maxRoughness)
	{
		ssrgen::gSsrCB base{ MakeBaseConstants(view, width, height, maxRoughness) };
		rhi::TextureDesc termDesc{};
		termDesc.width = width;
		termDesc.height = height;
		termDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		termDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle resolved{ graph.CreateTexture(u8"SsrResolved", termDesc) };
		const HistoryTextureHandles ssrHistoryHandles{ history.Import(graph, termDesc, view.GetHistoryKey()) };
		base.historyValid = ssrHistoryHandles.valid ? 1u : 0u;

		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };

		// ---- 2. 近傍レイ再利用(交点の色はトレースが取得済み)。 ----
		struct ResolvePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV intersect{};
			RGTextureSRV hitWorld{};
			RGTextureUAV resolved{};
		};
		(void)graph.AddComputePass<ResolvePassData>(u8"SsrResolve",
			[&](ComputePassBuilder& builder, ResolvePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.intersect = builder.Read(graph.CreateSRV(intersect));
				data.hitWorld = builder.Read(graph.CreateSRV(hitWorld));
				data.resolved = builder.Write(graph.CreateUAV(resolved));
			},
			[device = &_device, pipeline = _resolvePipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const ResolvePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.intersectSrv = registry.GetSrvIndex(data.intersect);
				constants.hitWorldSrv = registry.GetSrvIndex(data.hitWorld);
				constants.resolvedUav = registry.GetUavIndex(data.resolved);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		// ---- 3. テンポラル蓄積(出力 = 履歴 cur = ライティングが読む term)。 ----
		struct TemporalPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV resolved{};
			RGTextureSRV history{};
			RGTextureSRV velocity{}; // 反射面の履歴の再投影(無効 = カメラ再投影のみ)
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<TemporalPassData>(u8"SsrTemporal",
			[&](ComputePassBuilder& builder, TemporalPassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.resolved = builder.Read(graph.CreateSRV(resolved));
				if (ssrHistoryHandles.valid)
				{
					data.history = builder.Read(graph.CreateSRV(ssrHistoryHandles.prev));
					if (inputs.velocity.IsValid())
					{
						data.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
					}
				}
				data.output = builder.Write(graph.CreateUAV(ssrHistoryHandles.cur));
			},
			[device = &_device, pipeline = _temporalPipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const TemporalPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.resolvedSrv = registry.GetSrvIndex(data.resolved);
				constants.historySrv = data.history.IsValid() ? registry.GetSrvIndex(data.history) : 0u;
				constants.velocitySrv = data.velocity.IsValid() ? registry.GetSrvIndex(data.velocity) : rhi::InvalidBindlessIndex;
				constants.outputUav = registry.GetUavIndex(data.output);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		return ssrHistoryHandles.cur;
	}

	void SsrPass::AddSceneColorCapture(RenderGraph& graph, const RGTextureHandle sceneColor,
		const uint32_t width, const uint32_t height, const HistoryTextureHandles& colorHistory) const
	{
		ZEN_EXPECTS(colorHistory.cur.IsValid()); // 同じグラフの AddPasses が返した import 結果を渡す前提

		struct CapturePassData
		{
			RGTextureSRV source{};
			RGTextureUAV output{};
		};
		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };
		(void)graph.AddComputePass<CapturePassData>(u8"SsrColorCapture",
			[&](ComputePassBuilder& builder, CapturePassData& data)
			{
				data.source = builder.Read(graph.CreateSRV(sceneColor));
				data.output = builder.Write(graph.CreateUAV(colorHistory.cur));
			},
			[device = &_device, pipeline = _copyColorPipeline, width, height, groupsX, groupsY](
				const RenderGraphRegistry& registry, const CapturePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{};
				constants.width = width;
				constants.height = height;
				constants.sourceColorSrv = registry.GetSrvIndex(data.source);
				constants.outputUav = registry.GetUavIndex(data.output);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});
	}
}
