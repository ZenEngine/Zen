#include "DebugViewPass.h"
#include "../Common/HzbPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/DebugView.PsDebugView.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// TexelDensity ビューで「実寸が読めないマテリアル」に当てる参照テクスチャの辺長。生成マテリアルは
	// パラメータブロックのレイアウトが不定でアルベド欄の位置が分からないため、この辺長で代用する
	// (density = 1 が「この解像度でちょうど 1:1」の意味になる)。
	static CVarInt GCVarDebugViewLabel{ u8"r.DebugView.Label", 1,
		u8"デバッグ表示の左上にモード番号(DBG n)を描く(0 = 描かない。画像どうしを比べる撮影などで使う)" };
	static CVarInt GCVarDebugViewMeshletId{ u8"r.DebugView.MeshletId", 0,
		u8"Meshlet ビュー(viewport.viewmode 15)の色にメッシュレット番号 + 1 を 24 bit でそのまま書く(1。計測で画素をクラスタへ帰属させる用。"
		u8"2 = インスタンス番号 + 1(画素を資産へ帰属させる用。§42)。0 = 未被覆。左上のモード表示は描かない。MeshletCookQuality.md §28)" };
	static CVarInt GCVarDebugViewStreamingTexture{ u8"r.DebugView.StreamingTexture", 0,
		u8"TextureStreaming ビュー(viewport.viewmode 39)が見るテクスチャ: マテリアルのストリーミング対象の何枚目か(0..7。既定 0 = 先頭)" };
	static CVarInt GCVarDebugViewStreamingEncode{ u8"r.DebugView.StreamingEncode", 0,
		u8"TextureStreaming ビューの色の代わりに、画素ごとの「テクスチャの SRV 番号(R・G)と要る mip(B = 128 + (mip + 4) × 8)」を数値で書く"
		u8"(1。計測用: スクリーンショットをテクスチャごとに集計する。左上のモード表示は描かない)" };
	static CVarInt GCVarDebugViewTexelReference{ u8"r.DebugView.TexelReference", 1024,
		u8"TexelDensity ビューの参照テクスチャ辺長(px)。実寸が読めないマテリアルに適用" };

	DebugViewPass::DebugViewPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンの可視化 PSO。深度・ブレンド無し(選択バッファ → 表示用 LDR の変換のみ)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DebugView", "VsDebugView");
		desc.pixelShader = shaders.GetBytecode("Passes.DebugView", "PsDebugView");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DebugViewPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// RT 検証ビュー(RayQuery 入り)。非対応ハードでは PSO 生成が失敗するため対応時のみ作る。
		if (device.SupportsRayTracing())
		{
			desc.pixelShader = shaders.GetBytecode("Passes.DebugView", "PsDebugViewRt");
			desc.debugName = u8"DebugViewRtPipeline";
			_rtPipeline = psoCache.GetOrCreate(desc);
		}
	}

	DebugViewPass::~DebugViewPass()
	{
	}

	RGTextureHandle DebugViewPass::AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
		uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane, RenderView& view)
	{
		// RT モードは専用 PSO(RayQuery 入り)。非対応デバイスで RT モードが選ばれたら基本 PSO
		// (未知モード=マゼンタ)へフォールバックして落ちないようにする。
		const bool isRtMode{ DebugViewModeUsesRayTracing(mode) };
		const rhi::PipelineHandle pipeline{ (isRtMode && _rtPipeline.IsValid()) ? _rtPipeline : _pipeline };

		// バケット別マテリアル情報はパス定数へ値コピーする(実行ラムダは MeshletScene を掴まない)。
		// 32 = masked 分類と同じバケット上限の契約。超過分はコスト不明(0)扱いで色が青灰になるだけ。
		std::array<uint32_t, DebugViewInputs::kMaxBuckets> bucketInfoCopy{};
		const uint32_t bucketCountClamped{ inputs.bucketMaterialInfo != nullptr
			? (std::min)(inputs.bucketCount, DebugViewInputs::kMaxBuckets) : 0u };
		for (uint32_t i{ 0 }; i < bucketCountClamped; ++i)
		{
			bucketInfoCopy[i] = inputs.bucketMaterialInfo[i];
		}
		const uint32_t texelReference{ static_cast<uint32_t>(
			(std::max)(GCVarDebugViewTexelReference.Get(), 1)) };

		// カメラレイ復元(RT モード)。Meshlet モードは VS 再現用に viewProj そのものも要る。
		const Matrix44f viewProj{ view.GetViewProj() };
		const Matrix44f invViewProj{ viewProj.InverseFast() };
		const Vector3f cameraPos{ view.GetCameraPosition() };

		// TextureStreaming(34)用: マテリアルのサンプラの異方性の上限。CVar は RenderIntegration にある(名前で引く。無ければ 1 = 異方性なし)。
		// ここ(グラフを組む側)で引く: 実行ラムダはワーカーで走りうるので、ConsoleRegistry(ゲームスレッド前提)に触らない。
		uint32_t materialMaxAnisotropy{ 1 };
		if (const ICVar* const anisotropy{ ConsoleRegistry::Get().FindCVar(u8"r.Material.MaxAnisotropy") }; anisotropy != nullptr)
		{
			const String text{ anisotropy->GetValueString() };
			materialMaxAnisotropy = static_cast<uint32_t>(std::clamp(std::atoi(reinterpret_cast<const char*>(text.c_str())), 1, 16));
		}

		rhi::TextureDesc ldrDesc{};
		ldrDesc.width = width;
		ldrDesc.height = height;
		ldrDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		ldrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle debugColor{ graph.CreateTexture(u8"DebugViewColor", ldrDesc) };

		struct DebugViewPassData
		{
			RGTextureSRV albedo{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV depth{};
			RGTextureSRV ssao{};
			RGTextureSRV sceneColorHdr{};
			RGTextureSRV emissive{};  // Emissive / MaterialAo モード(G-Buffer3)
			RGBufferReadAccess autoExposure{}; // SceneColorHdr / AmbientSh モード(自動露出時のみ有効)
			RGTextureSRV hzb{};       // Hzb モードのみ有効(未生成なら無効)
			RGTextureSRV visBuffer{}; // Meshlet モードのみ有効(VisBuffer 経路に入っていなければ無効)
			RGBufferReadAccess counters{};    // 同上(S2H オーバーレイの実値)
			RGBufferReadAccess drawArgs{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess occludedFlags{}; // debug 赤塗り(無効 = debug off)
			RGBufferReadAccess slotClass{};     // RasterClass(hybrid 時のみ有効)
			RGBufferReadAccess overdraw{};      // Overdraw(計上時のみ有効)
			RGTextureSRV velocity{};            // Velocity(TAA/水パスが書いたときのみ有効)
			RGTextureSRV ssr{};                 // Ssr(r.SSR 有効かつ履歴確定時のみ)
			RGTextureSRV sssDiffuse{};          // SssDiffuse(r.SSS 有効かつ肌画素ありのときのみ)
			RGBufferReadAccess clusterLightCount{}; // LightComplexity(クラスタ有効時のみ)
			uint32_t materialParamsIndex{ 0xFFFFFFFFu }; // TexelDensity(宣言した SRV index。無効 = 読まない)
			RGTextureHandle output{};
		};
		const DebugViewPassData& pass{ graph.AddRasterPass<DebugViewPassData>(
			u8"Passes.DebugView",
			[&](RasterPassBuilder& builder, DebugViewPassData& passData)
			{
				// 選択モードが実際にサンプルする入力だけを Read 宣言する(対応は DebugView.slang の switch)。
				// 読まない入力の上流パス(SSAO/ライティング/スカイ/Bloom 等)は RenderGraph の参照カウント
				// カリングで自動的に消える=デバッグビュー中は表示に寄与しないパスを計算しない。
				const bool needAlbedo{ mode == DebugViewMode::Albedo || mode == DebugViewMode::Unlit
					|| mode == DebugViewMode::ShadingModel };
				const bool needNormal{ mode == DebugViewMode::Normal || mode == DebugViewMode::AmbientSh };
				const bool needRm{ mode == DebugViewMode::Roughness || mode == DebugViewMode::Metallic };
				const bool needDepth{ mode == DebugViewMode::Depth || mode == DebugViewMode::AmbientSh
					|| mode == DebugViewMode::PipelineAttribution || mode == DebugViewMode::Ssao
					|| mode == DebugViewMode::Unlit || mode == DebugViewMode::ShadingModel
					|| mode == DebugViewMode::WorldPosition || mode == DebugViewMode::LightComplexity
					|| mode == DebugViewMode::VolumetricFog || mode == DebugViewMode::TerrainWorldData
					|| mode == DebugViewMode::Emissive || mode == DebugViewMode::MaterialAo };
				const bool needEmissive{ mode == DebugViewMode::Emissive || mode == DebugViewMode::MaterialAo
					|| mode == DebugViewMode::Unlit }; // Unlit: Shading Model = Unlit の画素は G-Buffer3 の色
				const bool needSsao{ mode == DebugViewMode::Ssao };
				const bool needScene{ mode == DebugViewMode::SceneColorHdr || mode == DebugViewMode::Unlit
					|| mode == DebugViewMode::Luminance || mode == DebugViewMode::NumericCheck
					|| mode == DebugViewMode::TerrainWorldData };
				if (needAlbedo) { passData.albedo = builder.Read(graph.CreateSRV(inputs.albedo)); }
				if (needNormal) { passData.normal = builder.Read(graph.CreateSRV(inputs.normal)); }
				if (needRm) { passData.rm = builder.Read(graph.CreateSRV(inputs.rm)); }
				if (needDepth) { passData.depth = builder.Read(graph.CreateSRV(inputs.depth)); }
				if (needSsao && inputs.ssao.IsValid()) { passData.ssao = builder.Read(graph.CreateSRV(inputs.ssao)); } // SSAO Off 時は無効
				if (needScene) { passData.sceneColorHdr = builder.Read(graph.CreateSRV(inputs.sceneColorHdr)); }
				if (needEmissive && inputs.emissive.IsValid()) { passData.emissive = builder.Read(graph.CreateSRV(inputs.emissive)); }
				// RT 系はヒットのベースカラー・マスクの所在をマテリアルパラメータから読む(アルファテストは全 RT モード)。
				if (isRtMode && inputs.materials.handle.IsValid())
				{
					passData.materialParamsIndex = DeclareMaterialBufferRead(builder, inputs.materials);
				}
				// 露出を掛けて表示するモードは自動露出バッファも読む(通常描画=Tonemap と同じ明るさになる)。
				const bool needExposure{ needScene || mode == DebugViewMode::AmbientSh
					|| mode == DebugViewMode::Ssr || mode == DebugViewMode::VolumetricFog
					|| mode == DebugViewMode::SssDiffuse || mode == DebugViewMode::Emissive };
				if (needExposure && inputs.autoExposureState.IsValid())
				{
					passData.autoExposure = builder.Read(inputs.autoExposureState, rhi::PipelineAccess::SrvPixel);
				}
				// Hi-Z は Hzb モードでのみ生成される。全 mip の SRV を読む(シェーダが hzbMip で Load する)。
				if (inputs.hzb.IsValid())
				{
					passData.hzb = builder.Read(graph.CreateSRV(inputs.hzb));
				}
				// VisBuffer は Meshlet モードでのみ読む。**これを読むことでラスタパスがカリングされずに残る**
				// (リゾルブ以降は誰も読まないので消える = メッシュレット経路だけを切り出して観測できる)。
				if (mode == DebugViewMode::Meshlet && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
					// カリング出力そのもの(S2H で画面へ印字)。ラスタが空でも args/可視リストの実値が読める。
					passData.counters = builder.Read(inputs.meshletCounters, rhi::PipelineAccess::SrvPixel);
					passData.drawArgs = builder.Read(inputs.meshletDispatchArgs, rhi::PipelineAccess::SrvPixel);
					passData.visibleList = builder.Read(inputs.meshletVisibleList, rhi::PipelineAccess::SrvPixel);
					if (inputs.meshletOccludedFlags.IsValid())
					{
						passData.occludedFlags = builder.Read(inputs.meshletOccludedFlags, rhi::PipelineAccess::SrvPixel);
					}
				}
				// パイプライン帰属(14)は VisBuffer と深度だけで判定する(メッシュレットのオーバーレイ用バッファは不要)。
				// VisBuffer を読むことでラスタパスがカリングされずに残る(= 帰属の緑が正しく出る)。
				if (mode == DebugViewMode::PipelineAttribution && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
				}
				// MPH ビュー(15-17): payload → 可視リスト → インスタンス(bindless)で復元する。
				if ((mode == DebugViewMode::TriangleDensity || mode == DebugViewMode::ClusterLod
					|| mode == DebugViewMode::RasterClass) && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
					if (inputs.meshletVisibleList.IsValid())
					{
						passData.visibleList = builder.Read(inputs.meshletVisibleList, rhi::PipelineAccess::SrvPixel);
					}
					if (mode == DebugViewMode::RasterClass && inputs.meshletSlotClass.IsValid())
					{
						passData.slotClass = builder.Read(inputs.meshletSlotClass, rhi::PipelineAccess::SrvPixel);
					}
				}
				// ---- シェーディング内訳ビュー(20-28)。各モードが実際に見る 1 枚だけを読む ----
				if (mode == DebugViewMode::Velocity && inputs.velocity.IsValid())
				{
					passData.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
				}
				if (mode == DebugViewMode::Ssr && inputs.ssr.IsValid())
				{
					passData.ssr = builder.Read(graph.CreateSRV(inputs.ssr));
				}
				if ((mode == DebugViewMode::SssDiffuse || mode == DebugViewMode::SssThickness) && inputs.sssDiffuse.IsValid())
				{
					passData.sssDiffuse = builder.Read(graph.CreateSRV(inputs.sssDiffuse));
				}
				// LightComplexity: 件数バッファを読む = クラスタカリングのコンピュートパスが
				// 参照カウントで残る(= ライティングを積まずにカリング結果だけを観測できる)。
				if (mode == DebugViewMode::LightComplexity && inputs.clusterLightCount.IsValid())
				{
					passData.clusterLightCount = builder.Read(inputs.clusterLightCount, rhi::PipelineAccess::SrvPixel);
				}
				// アセット同定ビュー(29-32): VisBuffer を読む = ラスタパスがカリングされずに残る。
				// スロットテーブル/インスタンスは bindless index 直渡し(MeshletScene 所有の永続バッファ)。
				// TextureStreaming(34)も同じ経路(三角形の UV 密度 + スロットごとの先頭テクスチャ + 常駐下限 mip 表)。
				if ((mode == DebugViewMode::MaterialId || mode == DebugViewMode::ObjectId
					|| mode == DebugViewMode::TexelDensity || mode == DebugViewMode::ShaderComplexity
					|| mode == DebugViewMode::TextureStreaming || mode == DebugViewMode::MeshUvDensity
					|| mode == DebugViewMode::PrimitiveDistance)
					&& inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
					if (inputs.meshletVisibleList.IsValid())
					{
						passData.visibleList = builder.Read(inputs.meshletVisibleList, rhi::PipelineAccess::SrvPixel);
					}
					// TexelDensity だけがマテリアルパラメータを読む(アルベドテクスチャの実寸)。
					// MaterialSystem の順序契約どおり、SRV index は宣言の戻り値を使う。
					if (mode == DebugViewMode::TexelDensity && inputs.materials.handle.IsValid())
					{
						passData.materialParamsIndex = DeclareMaterialBufferRead(builder, inputs.materials);
					}
				}
				// Overdraw(18): ラスタが計上したカウンタバッファ(読むことでラスタパスがカリングされずに残る)。
				if (mode == DebugViewMode::Overdraw && inputs.overdraw.IsValid())
				{
					passData.overdraw = builder.Read(inputs.overdraw, rhi::PipelineAccess::SrvPixel);
				}
				passData.output = builder.UseColorTarget(graph.CreateRTV(debugColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline, mode, exposure, nearPlane, invViewProj, viewProj, cameraPos,
				tlasSrv = inputs.tlasSrv, shadeTableSrv = inputs.shadeTableSrv,
				shadeTableOffset = inputs.shadeTableOffset, ambientShSrv = inputs.ambientShSrv,
				hzbMip = inputs.hzbMip, meshletInstancesSrv = inputs.meshletInstancesSrv, meshletMeshesSrv = inputs.meshletMeshesSrv,
				fogVolumeSrv = inputs.fogVolumeSrv, fogMaxDistance = inputs.fogMaxDistance,
				clusterGrid = inputs.clusterGrid, meshletSlotsSrv = inputs.meshletSlotsSrv, swRasterAll = inputs.swRasterAll,
				meshletSlotTexturesSrv = inputs.meshletSlotTexturesSrv, meshletSlotUvDensitySrv = inputs.meshletSlotUvDensitySrv,
				materialMaxAnisotropy,
				bucketInfo = bucketInfoCopy, bucketCount = bucketCountClamped,
				texelReference = texelReference, terrainWorldData = inputs.terrainWorldData,
				terrainWorldDataSlot = inputs.terrainWorldDataSlot, width, height](
				const RenderGraphRegistry& registry, const DebugViewPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DebugView.slang の DebugViewPassConstants の生成ミラー。
				shadergen::gDebugViewConstantsCB constants{};
				constants.mode = static_cast<uint32_t>(mode);
				constants.meshletIdEncode = static_cast<uint32_t>((std::max)(GCVarDebugViewMeshletId.Get(), 0));
				// 番号の書き出しでは左上のモード表示を描かない(画素の値 = 番号でなくなる)。
				constants.streamingTextureIndex = static_cast<uint32_t>(std::clamp(GCVarDebugViewStreamingTexture.Get(), 0, 7));
				constants.streamingEncode = GCVarDebugViewStreamingEncode.Get() != 0 ? 1u : 0u;
				constants.hideLabel = (GCVarDebugViewLabel.Get() == 0 || constants.meshletIdEncode != 0 || constants.streamingEncode != 0) ? 1u : 0u;
				// 宣言していない入力は 0xFFFFFFFF(未使用)。選択モードが使う index だけが有効になる。
				constants.albedoIndex = passData.albedo.IsValid() ? registry.GetSrvIndex(passData.albedo) : 0xFFFFFFFFu;
				constants.normalIndex = passData.normal.IsValid() ? registry.GetSrvIndex(passData.normal) : 0xFFFFFFFFu;
				constants.rmIndex = passData.rm.IsValid() ? registry.GetSrvIndex(passData.rm) : 0xFFFFFFFFu;
				constants.depthIndex = passData.depth.IsValid() ? registry.GetSrvIndex(passData.depth) : 0xFFFFFFFFu;
				constants.ssaoIndex = passData.ssao.IsValid() ? registry.GetSrvIndex(passData.ssao) : 0xFFFFFFFFu;
				constants.sceneColorIndex = passData.sceneColorHdr.IsValid() ? registry.GetSrvIndex(passData.sceneColorHdr) : 0xFFFFFFFFu;
				constants.emissiveIndex = passData.emissive.IsValid() ? registry.GetSrvIndex(passData.emissive) : 0xFFFFFFFFu;
				constants.exposure = exposure;
				constants.exposureBufferIndex = passData.autoExposure.IsValid() ? registry.GetSrvIndex(passData.autoExposure) : 0xFFFFFFFFu;
				constants.nearPlane = nearPlane;
				constants.tlasIndex = tlasSrv;
				constants.shadeTableIndex = shadeTableSrv;
				constants.shadeTableOffset = shadeTableOffset;
				constants.invViewProj = invViewProj;
				constants.cameraPos = cameraPos;
				constants.ambientShIndex = ambientShSrv;
				constants.hzbIndex = passData.hzb.IsValid() ? registry.GetSrvIndex(passData.hzb) : 0xFFFFFFFFu;
				constants.hzbMip = hzbMip;
				// Hi-Z は 2 冪サイズ(画面全体がその全域へ写っている)。シェーダは uv で引くのでサイズが要る。
				constants.hzbWidth = HzbPass::HalfDimension(width);
				constants.hzbHeight = HzbPass::HalfDimension(height);
				constants.visBufferIndex = passData.visBuffer.IsValid() ? registry.GetSrvIndex(passData.visBuffer) : 0xFFFFFFFFu;
				constants.meshletInstancesIndex = meshletInstancesSrv;
				constants.meshletMeshesIndex = meshletMeshesSrv;
				constants.countersIndex = passData.counters.IsValid() ? registry.GetSrvIndex(passData.counters) : 0xFFFFFFFFu;
				constants.drawArgsIndex = passData.drawArgs.IsValid() ? registry.GetSrvIndex(passData.drawArgs) : 0xFFFFFFFFu;
				constants.visibleListIndex = passData.visibleList.IsValid() ? registry.GetSrvIndex(passData.visibleList) : 0xFFFFFFFFu;
				constants.occludedFlagsIndex = passData.occludedFlags.IsValid() ? registry.GetSrvIndex(passData.occludedFlags) : 0xFFFFFFFFu;
				constants.meshletViewProj = viewProj;
				constants.slotClassIndex = passData.slotClass.IsValid() ? registry.GetSrvIndex(passData.slotClass) : 0xFFFFFFFFu;
				constants.swRasterAll = swRasterAll ? 1u : 0u;
				constants.overdrawIndex = passData.overdraw.IsValid() ? registry.GetSrvIndex(passData.overdraw) : 0xFFFFFFFFu;
				constants.screenWidth = width;
				constants.screenHeight = height;
				// ---- シェーディング内訳ビュー(20-28)----
				constants.velocityIndex = passData.velocity.IsValid() ? registry.GetSrvIndex(passData.velocity) : 0xFFFFFFFFu;
				constants.ssrIndex = passData.ssr.IsValid() ? registry.GetSrvIndex(passData.ssr) : 0xFFFFFFFFu;
				constants.sssIndex = passData.sssDiffuse.IsValid() ? registry.GetSrvIndex(passData.sssDiffuse) : 0xFFFFFFFFu;
				constants.fogVolumeIndex = fogVolumeSrv; // グラフ外の永続ボリューム(bindless index 直渡し)
				constants.fogMaxDistance = fogMaxDistance;
				constants.clusterCountIndex = passData.clusterLightCount.IsValid()
					? registry.GetSrvIndex(passData.clusterLightCount) : 0xFFFFFFFFu;
				constants.clusterGridX = clusterGrid.gridX;
				constants.clusterGridY = clusterGrid.gridY;
				constants.clusterGridZ = clusterGrid.gridZ;
				constants.clusterTileSizePx = clusterGrid.tileSizePx;
				constants.clusterMaxLights = clusterGrid.maxLightsPerCluster;
				constants.clusterZNear = clusterGrid.zNear;
				constants.clusterZFar = clusterGrid.zFar;
				// ---- アセット同定ビュー(29-32)----
				constants.slotsIndex = meshletSlotsSrv;
				constants.slotTexturesIndex = meshletSlotTexturesSrv; // TextureStreaming(34)
				constants.slotUvDensityIndex = meshletSlotUvDensitySrv; // MeshUvDensity(39)/ PrimitiveDistance(40)
				constants.maxAnisotropy = materialMaxAnisotropy; // TextureStreaming(34)の「要る mip」をサンプラの mip 選択に合わせる
				constants.bucketCount = bucketCount;
				constants.texelDensityReference = texelReference;
				constants.materialParamsIndex = passData.materialParamsIndex;
				// 地形 WorldData ビュー(33): 最初の地形の参照(無効 = 地形なし)。ノードテクスチャは bindless。
				constants.terrainTableSrv = terrainWorldData.IsValid() ? terrainWorldData.tableSrv : 0xFFFFFFFFu;
				constants.terrainSectorsX = terrainWorldData.sectorsX;
				constants.terrainSectorsZ = terrainWorldData.sectorsZ;
				constants.terrainLodCount = terrainWorldData.lodCount;
				constants.terrainOriginX = terrainWorldData.originX;
				constants.terrainOriginZ = terrainWorldData.originZ;
				constants.terrainSectorSize = terrainWorldData.sectorSizeMeters;
				constants.terrainSampleSpacing = terrainWorldData.sampleSpacing;
				constants.terrainHeightOffset = terrainWorldData.heightOffset;
				constants.terrainHeightScale = terrainWorldData.heightScale;
				constants.terrainNodeCount = terrainWorldData.nodeCount;
				constants.terrainSlot = terrainWorldDataSlot;
				static_assert(sizeof(constants.bucketMaterialInfo) == DebugViewInputs::kMaxBuckets * sizeof(uint32_t),
					"bucketMaterialInfo の生成ミラーは uint4×8 = 32 バケットである前提");
				std::memcpy(&constants.bucketMaterialInfo, bucketInfo.data(), sizeof(constants.bucketMaterialInfo));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
