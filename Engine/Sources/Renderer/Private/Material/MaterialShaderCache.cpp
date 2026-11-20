#include <ZnRenderer/MaterialShaderCache.h>
#include "../Shadow/ShadowDrawSupport.h" // ApplyShadowCulling(シャドウ PSO の面の扱い)
#include "../GBuffer/GBufferPass.h" // G-Buffer MRT フォーマットの単一定義(ターゲットとの不一致防止)
#include "../VisBuffer/VisBufferPass.h" // kVisBufferFormat(マスクラスタのターゲット契約を opaque と共有)
#include "../Translucency/TranslucentPass.h" // kSceneColorHdrFormat(半透明 forward のターゲット契約を共有)
#include <ZnCore/Containers/StringView.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/InlineString.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialShaderCache, Info, All);

		/** 頂点経路 → 共有 VS エントリ(package, entry)。経路を足すときはここに 1 行足す。 */
		struct VertexEntry final
		{
			const char* package;
			const char* entry;
		};
		[[nodiscard]] VertexEntry VertexEntryOf(MaterialVertexPath path) noexcept
		{
			switch (path)
			{
			case MaterialVertexPath::WaterForward: // 水専用 VS(前フレーム頂点から velocity)
				return VertexEntry{ "Passes.OceanForward", "VsOceanWater" };
			case MaterialVertexPath::ParticleSprite: // エフェクトの粒(表示 SoA から板を展開)
				return VertexEntry{ "Passes.EffectSprite", "VsEffectSprite" };
			case MaterialVertexPath::ParticleMesh: // エフェクトの粒のメッシュ(表示 SoA の変換でメッシュの頂点を置く)
				return VertexEntry{ "Passes.EffectMesh", "VsEffectMesh" };
			case MaterialVertexPath::ParticleRibbon: // エフェクトの粒の帯
				return VertexEntry{ "Passes.EffectRibbon", "VsEffectRibbon" };
			case MaterialVertexPath::DecalOutside: // デカールの箱(インスタンス描画)
			case MaterialVertexPath::DecalInside:
				return VertexEntry{ "Passes.Decal", "VsDecalBox" };
			case MaterialVertexPath::ShadowDepth:    // VS は Standard と共用(b1=ライト viewProj 差し替え規約)
			case MaterialVertexPath::ShadowDistance: // 同上(面ごとの 90° 透視 viewProj)
			case MaterialVertexPath::TranslucentForward: // VS は Standard と共用(頂点変換は不透明と同一)
			case MaterialVertexPath::Standard:
			default:
				return VertexEntry{ "Passes.MeshGBuffer", "VsMeshGBufferMaterial" };
			}
		}

		/**
		* DXIL コンテナ(DXBC 形式)の 'DXIL' パートからシェーダ種別を読む(0=Pixel … 5=Compute。読めない = 0xFFFFFFFF)。
		* コンテナ: "DXBC" + digest 16B + version 4B + size 4B + partCount 4B + partOffsets[]。パート: fourCC 4B + size 4B +
		* データ(DXIL の先頭 uint32 = ProgramVersion。上位 16bit がシェーダ種別)。
		*/
		[[nodiscard]] uint32_t MaterialDxilShaderKind(const Span<const std::byte> bytecode) noexcept
		{
			const auto readU32 = [&](const size_t offset) -> uint32_t
			{
				uint32_t value{ 0 };
				std::memcpy(&value, bytecode.data() + offset, sizeof(value));
				return value;
			};
			constexpr size_t kHeaderBytes{ 32 };
			if (bytecode.size() < kHeaderBytes || std::memcmp(bytecode.data(), "DXBC", 4) != 0)
			{
				return 0xFFFFFFFFu;
			}
			const uint32_t partCount{ readU32(28) };
			for (uint32_t part = 0; part < partCount; ++part)
			{
				const size_t tableOffset{ kHeaderBytes + size_t{ part } * 4 };
				if (tableOffset + 4 > bytecode.size())
				{
					break;
				}
				const size_t partOffset{ readU32(tableOffset) };
				if (partOffset + 12 > bytecode.size())
				{
					continue;
				}
				if (std::memcmp(bytecode.data() + partOffset, "DXIL", 4) == 0)
				{
					return readU32(partOffset + 8) >> 16;
				}
			}
			return 0xFFFFFFFFu;
		}
		constexpr uint32_t kDxilShaderKindCompute{ 5 };
	}

	MaterialShaderCache::MaterialShaderCache(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
		, _shaders{ shaders }
	{
		// 既定マテリアル(固定 PBR)。エンジン組み込みの PS を頂点経路ごとの共有 VS と組む。
		_defaultPipelines[static_cast<size_t>(MaterialVertexPath::Standard)] = CreateGBufferPipeline(
			MaterialVertexPath::Standard,
			shaders.GetBytecode("Passes.MeshGBuffer", "PsMeshGBufferDefault"), u8"MeshGBufferDefaultPipeline");
		_defaultPipelines[static_cast<size_t>(MaterialVertexPath::VisBufferResolve)] = CreateGBufferPipeline(
			MaterialVertexPath::VisBufferResolve,
			shaders.GetBytecode("Passes.VisBufferResolve", "CsVisBufferResolveDefault"),
			u8"VisBufferResolveDefaultPipeline");
		// 半透明 forward の既定 = マゼンタ 50%(premultiplied)。cook 産 forward PS の欠落/生成失敗でも
		// 「見えるが明らかに壊れている」で描画は止めない(既定不透明 PBR へ落とすと不透明化して紛れるため専用)。
		_defaultPipelines[static_cast<size_t>(MaterialVertexPath::TranslucentForward)] = CreateGBufferPipeline(
			MaterialVertexPath::TranslucentForward,
			shaders.GetBytecode("Passes.MeshGBuffer", "PsMeshForwardDefault"),
			u8"MeshForwardDefaultPipeline");
		// 鏡映(det<0)インスタンス用の winding 反転バリアント(Back cull の経路のみ)。
		// レガシー raster は per-instance で index を入れ替えられないため PSO 側で反転する。
		_defaultMirroredPipelines[static_cast<size_t>(MaterialVertexPath::Standard)] = CreateGBufferPipeline(
			MaterialVertexPath::Standard,
			shaders.GetBytecode("Passes.MeshGBuffer", "PsMeshGBufferDefault"),
			u8"MeshGBufferDefaultMirroredPipeline", Span<const std::byte>{}, /*mirrored*/ true);
		_defaultMirroredPipelines[static_cast<size_t>(MaterialVertexPath::TranslucentForward)] = CreateGBufferPipeline(
			MaterialVertexPath::TranslucentForward,
			shaders.GetBytecode("Passes.MeshGBuffer", "PsMeshForwardDefault"),
			u8"MeshForwardDefaultMirroredPipeline", Span<const std::byte>{}, /*mirrored*/ true);
	}

	MaterialShaderCache::~MaterialShaderCache()
	{
		for (auto& [key, pipeline] : _pipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
		for (rhi::PipelineHandle& pipeline : _defaultPipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
		for (rhi::PipelineHandle& pipeline : _defaultMirroredPipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
	}

	namespace
	{
		/** 関数を抜ける時に、経過時間を累計へ足す(計測用)。 */
		struct LookupTimer final
		{
			explicit LookupTimer(double& total) noexcept : _total{ total } {}
			~LookupTimer() { _total += _start.ElapsedAsSeconds(); }
			LookupTimer(const LookupTimer&) = delete;
			LookupTimer& operator=(const LookupTimer&) = delete;

			double& _total;
			PlatformInstant _start{ PlatformInstant::Now() };
		};
	}

	rhi::PipelineHandle MaterialShaderCache::GetOrCreate(std::string_view sourceHash,
		Span<const std::byte> psBytecode, MaterialVertexPath path, Span<const std::byte> vsBytecode,
		bool mirrored, bool twoSided, bool separateLayer)
	{
		const LookupTimer timer{ _lookupSeconds };
		if (sourceHash.empty())
		{
			return DefaultPipeline(path, mirrored);
		}

		// **キャッシュ照合はバイトコード検査より先**に行う: ResMaterial の DXIL は PSO 化後に
		// EvictCpuBulk で解放され得る(residency)。既存 PSO のヒットにバイト列は不要なので、
		// evict 済み(= Span が空)でも同一 sourceHash の再解決はここで正しくヒットする。
		PipelineKey key{ std::string{ sourceHash }, path, mirrored, twoSided, separateLayer };
		const auto it{ _pipelines.find(key) };
		if (it != _pipelines.end())
		{
			return it->second;
		}

		// PS 空は原則フォールバック。例外 = ShadowDepth の「生成 VS のみ」(Opaque+WPO の depth-only
		// シャドウ。PS 無しでも頂点オフセットは VS が適用する)。evict 済みでキャッシュも無い
		// (稀: 消費側が EnsureCpuBulk で復旧するまでの窓)もここに落ちて既定で描画継続する。
		const bool depthOnlyWithVertex{ path == MaterialVertexPath::ShadowDepth && !vsBytecode.empty() };
		if (psBytecode.empty() && !depthOnlyWithVertex)
		{
			return DefaultPipeline(path, mirrored);
		}
		// リゾルブはコンピュート(2026-09 以前の cook は同じチャンクにピクセルシェーダを焼いていた)。種別が違う =
		// 再 cook 前の古い成果物: 既定へ倒すと別マテリアルの見た目になるので**無効**を返す(呼び出し側は
		// resolvePipeline 無効 = メッシュレット経路に乗せずレガシー描画で正しく描く)。
		if (path == MaterialVertexPath::VisBufferResolve && MaterialDxilShaderKind(psBytecode) != kDxilShaderKindCompute)
		{
			if (!_warnedStaleResolve)
			{
				_warnedStaleResolve = true;
				ZEN_LOG(LogMaterialShaderCache, Warning,
					u8"[MaterialShaderCache] VisBuffer リゾルブのシェーダがコンピュートではありません(古い cook)。"
					u8"再 cook されるまで該当マテリアルはレガシー描画で描きます");
			}
			return rhi::PipelineHandle{};
		}

		if (_deferCreation)
		{
			// 同期点の中: 作らない。前に作れなかった物は、今までの失敗の時と同じく既定へ倒す。
			if (_deferredFailed.contains(key))
			{
				return DefaultPipeline(path, mirrored);
			}
			QueueDeferredCreation(key, /*receiverMark=*/false, psBytecode, vsBytecode);
			++_deferredMisses;
			return rhi::PipelineHandle{};
		}
		const rhi::PipelineHandle pipeline{ CreateAndCache(key, psBytecode, vsBytecode) };
		// 生成失敗はフォールバックで描画継続(エディタを止めない)。分離半透明の層でも既定(SceneColorHdr 用ブレンド)で描く
		// = 透過率が蓄積されず背景が残らないが、診断のマゼンタが見えればよい。
		return pipeline.IsValid() ? pipeline : DefaultPipeline(path, mirrored);
	}

	rhi::PipelineHandle MaterialShaderCache::CreateAndCache(const PipelineKey& key, const Span<const std::byte> psBytecode,
		const Span<const std::byte> vsBytecode)
	{
		// PSO は同一ソース(=同一グラフ構造)のマテリアル間で共有されるため、デバッグ名は特定の
		// マテリアル名ではなくソースハッシュ(先頭16桁)で識別する。PIX/RenderDoc のキャプチャから
		// cook 生成物(znasset の SourceHash)へ突き合わせるための帯域外アイデンティティ。
		TInlineString<char8_t, 64> debugName{ u8"MeshGBufferMaterial_" };
		debugName.Append(TStringView<char8_t>{ reinterpret_cast<const char8_t*>(key.sourceHash.data()),
			key.sourceHash.size() < 16 ? key.sourceHash.size() : 16 });
		const rhi::PipelineHandle pipeline{ CreateGBufferPipeline(
			key.vertexPath, psBytecode, debugName.c_str(), vsBytecode, key.mirrored, key.twoSided, key.separateLayer) };
		if (pipeline.IsValid())
		{
			++_createdPipelines;
			_pipelines.emplace(key, pipeline);
		}
		return pipeline;
	}

	rhi::PipelineHandle MaterialShaderCache::CreateAndCacheReceiverMark(const PipelineKey& key, const Span<const std::byte> vsBytecode)
	{
		TInlineString<char8_t, 64> debugName{ u8"ShadowReceiverMarkMaterial_" };
		debugName.Append(TStringView<char8_t>{ reinterpret_cast<const char8_t*>(key.sourceHash.data()),
			key.sourceHash.size() < 16 ? key.sourceHash.size() : 16 });
		const rhi::PipelineHandle pipeline{ CreateGBufferPipeline(MaterialVertexPath::ShadowReceiverMark,
			_shaders.GetBytecode("Passes.ShadowReceiverHzb", "PsReceiverMarkMaterial"), debugName.c_str(), vsBytecode) };
		if (pipeline.IsValid())
		{
			++_createdPipelines;
			_pipelines.emplace(key, pipeline);
		}
		return pipeline;
	}

	void MaterialShaderCache::QueueDeferredCreation(const PipelineKey& key, const bool receiverMark,
		const Span<const std::byte> psBytecode, const Span<const std::byte> vsBytecode)
	{
		if (!_deferredQueued.insert(key).second)
		{
			return; // 要求済み
		}
		DeferredCreation& creation{ _deferredQueue.emplace_back() };
		creation.key = key;
		creation.receiverMark = receiverMark;
		creation.ps.assign(psBytecode.begin(), psBytecode.end());
		creation.vs.assign(vsBytecode.begin(), vsBytecode.end());
	}

	void MaterialShaderCache::BeginDeferredCreation() noexcept
	{
		_deferCreation = true;
		_deferredMisses = 0;
	}

	uint32_t MaterialShaderCache::EndDeferredCreation() noexcept
	{
		_deferCreation = false;
		return _deferredMisses;
	}

	void MaterialShaderCache::ProcessDeferredCreations(const uint32_t maxCount)
	{
		if (_deferredQueue.empty())
		{
			return;
		}
		const size_t count{ maxCount == 0 ? _deferredQueue.size() : (std::min)(_deferredQueue.size(), static_cast<size_t>(maxCount)) };
		for (size_t i{ 0 }; i < count; ++i)
		{
			const DeferredCreation& creation{ _deferredQueue[i] };
			_deferredQueued.erase(creation.key);
			if (_pipelines.contains(creation.key))
			{
				continue; // 待っている間に、その場で作る経路(プレビュー・ツール)が作った
			}
			const Span<const std::byte> ps{ creation.ps.data(), creation.ps.size() };
			const Span<const std::byte> vs{ creation.vs.data(), creation.vs.size() };
			const rhi::PipelineHandle pipeline{ creation.receiverMark
				? CreateAndCacheReceiverMark(creation.key, vs) : CreateAndCache(creation.key, ps, vs) };
			if (!pipeline.IsValid())
			{
				_deferredFailed.insert(creation.key);
			}
		}
		_deferredQueue.erase(_deferredQueue.begin(), _deferredQueue.begin() + static_cast<std::ptrdiff_t>(count));
		++_deferredSerial;
	}

	void MaterialShaderCache::BeginFrame()
	{
		// 準備の予算(§7-6): 1 フレームに作る PSO の数の上限。時間ではなく件数で置く。0 = 無制限。
		static CVarInt maxPerFrame{ u8"r.AssetPrep.MaxPipelinesPerFrame", 0,
			u8"1 フレームに生成するマテリアルの PSO の数の上限(0 = 無制限)" };
		ProcessDeferredCreations(static_cast<uint32_t>((std::max)(maxPerFrame.Get(), 0)));
	}

	rhi::PipelineHandle MaterialShaderCache::GetOrCreateShadowReceiverMark(std::string_view sourceHash,
		Span<const std::byte> vsBytecode)
	{
		const LookupTimer timer{ _lookupSeconds };
		if (sourceHash.empty())
		{
			return rhi::PipelineHandle{};
		}
		// キャッシュ照合を先に(DXIL は PSO 化後に evict される = GetOrCreate と同じ規約)。
		PipelineKey key{ std::string{ sourceHash }, MaterialVertexPath::ShadowReceiverMark, false, false };
		const auto it{ _pipelines.find(key) };
		if (it != _pipelines.end())
		{
			return it->second;
		}
		if (vsBytecode.empty())
		{
			return rhi::PipelineHandle{}; // WPO 無し = 共有の印 PSO で描く
		}
		if (_deferCreation)
		{
			if (_deferredFailed.contains(key))
			{
				return rhi::PipelineHandle{};
			}
			QueueDeferredCreation(key, /*receiverMark=*/true, Span<const std::byte>{}, vsBytecode);
			++_deferredMisses;
			return rhi::PipelineHandle{};
		}
		return CreateAndCacheReceiverMark(key, vsBytecode);
	}

	rhi::PipelineHandle MaterialShaderCache::CreateGBufferPipeline(MaterialVertexPath path,
		Span<const std::byte> psBytecode, const char8_t* debugName, Span<const std::byte> vsBytecode,
		bool mirrored, bool twoSided, bool separateLayer) const
	{
		if (path == MaterialVertexPath::SurfaceBake)
		{
			// RT のヒット面の焼き: **コンピュート PSO**(RtSurfaceBakeCache が MI ごとのパラメータブロックで dispatch する)。
			if (MaterialDxilShaderKind(psBytecode) != kDxilShaderKindCompute)
			{
				return rhi::PipelineHandle{}; // 壊れた成果物 = 焼かない(RT は解析の値のまま)
			}
			rhi::ComputePipelineDesc computeDesc{};
			computeDesc.computeShader = psBytecode;
			computeDesc.debugName = debugName;
			return _device.CreateComputePipeline(computeDesc);
		}
		if (path == MaterialVertexPath::VisBufferResolve)
		{
			// VisBuffer マテリアルリゾルブ: **コンピュート PSO**(バイトコード = VisBufferResolveComputeStage<M> の CS)。
			// 分類 CS が詰めた quad リストをバケット毎 DispatchIndirect で回し、G-Buffer へ UAV で書く(VisBufferResolvePass)。
			rhi::ComputePipelineDesc computeDesc{};
			computeDesc.computeShader = psBytecode;
			computeDesc.debugName = debugName;
			return _device.CreateComputePipeline(computeDesc);
		}
		if (path == MaterialVertexPath::VisBufferMask)
		{
			// VisBuffer マスクラスタ: **メッシュ PSO**(MS = エンジン共有の masked 変種、PS = cook 産
			// マスク評価)。ステートは opaque の VisBufferRaster PSO(VisBufferPass)と完全一致させる
			// (深度契約が割れると masked だけ深度タイの勝敗が変わる)。
			rhi::MeshPipelineDesc meshDesc{};
			meshDesc.meshShader = _shaders.GetBytecode("Passes.VisBufferRaster", "MsVisBufferRasterMasked");
			meshDesc.pixelShader = psBytecode;
			// 両面(Foliage.md M1)は cull None。片面は opaque の VisBufferRaster PSO(VisBufferPass)と一致(Back)。
			meshDesc.raster.cullMode = twoSided ? rhi::CullMode::None : rhi::CullMode::Back;
			meshDesc.depthStencil.depthTestEnable = true;
			meshDesc.depthStencil.depthWriteEnable = true;
			meshDesc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
			meshDesc.numColorTargets = 1;
			meshDesc.colorFormats[0] = kVisBufferFormat;
			meshDesc.depthFormat = kGBufferDepthFormat;
			meshDesc.debugName = debugName;
			return _device.CreateMeshPipeline(meshDesc);
		}
		if (path == MaterialVertexPath::MeshletShadowMask)
		{
			// メッシュレット影の Masked: **メッシュ PSO**(MS = エンジン共有の Masked 影、PS = VisBufferMask と同じ cook 産)。
			// ステートは MeshletShadowPass の深度 PSO と**完全一致**させる(バイアス・面の扱いがずれると Masked の面だけアクネが出る)。
			// 鏡映は MS が添字を入れ替えるので PSO は片面 / 両面の 2 種だけ(mirrored は使わない)。
			rhi::MeshPipelineDesc meshDesc{};
			meshDesc.meshShader = _shaders.GetBytecode("Passes.MeshletShadowRaster", "MsMeshletShadowRasterMasked");
			meshDesc.pixelShader = psBytecode;
			ApplyShadowCulling(meshDesc, twoSided ? ShadowCullVariant::TwoSided : ShadowCullVariant::SingleSided);
			meshDesc.raster.depthClipEnable = false;
			meshDesc.raster.depthBias = 32;
			meshDesc.raster.slopeScaledDepthBias = 2.5f;
			meshDesc.depthStencil.depthTestEnable = true;
			meshDesc.depthStencil.depthWriteEnable = true;
			meshDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
			meshDesc.numColorTargets = 0;
			meshDesc.depthFormat = rhi::TextureFormat::D32_Float;
			meshDesc.debugName = debugName;
			return _device.CreateMeshPipeline(meshDesc);
		}

		// G-Buffer パス固定のステート(MRT 3 枚 + reverse-Z 深度)。パス/ステートの次元を足すときは
		// キーと一緒にここをパラメータ化する。
		// WPO マテリアルは cook 産の生成 VS(頂点オフセット適用)で共有 VS を差し替える。
		const VertexEntry vertex{ VertexEntryOf(path) };
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = !vsBytecode.empty() ? vsBytecode : _shaders.GetBytecode(vertex.package, vertex.entry);
		desc.pixelShader = psBytecode;
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		if (path == MaterialVertexPath::ShadowDepth)
		{
			// Masked 用シャドウ depth: 共通シャドウ PSO(CascadedShadowRenderer / LocalShadowRenderer /
			// MeshletShadowPass)と**ステートを一致**させる(バイアス差 = マスク面だけアクネが出るため)。
			// 値は全消費側でハードコード共有されている慣習値(32 / 2.5)。
			// 面の扱い(片面は表面だけ・両面は両方・鏡映は巻き順反転)は共通シャドウ PSO と同じ規約(ShadowDrawSupport.h)。
			ApplyShadowCulling(desc, ShadowCullVariantOf(twoSided, mirrored));
			desc.raster.depthClipEnable = false;             // パンケーキング
			desc.raster.depthBias = 32;
			desc.raster.slopeScaledDepthBias = 2.5f;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
			desc.numColorTargets = 0;
			desc.depthFormat = rhi::TextureFormat::D32_Float;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		if (path == MaterialVertexPath::ShadowReceiverMark)
		{
			// 影の受光面の印(WPO の半透明・水): CascadedShadowRenderer の共有の印 PSO と同じステート(色なし・シーン深度に
			// read-only で GreaterEqual = reverse-Z で不透明に隠れた画素を捨てる・cull None = 表裏とも受光面)。PS は UAV へ印す。
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = false;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual;
			desc.numColorTargets = 0;
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		if (path == MaterialVertexPath::ShadowDistance)
		{
			// Masked 用ポイントライト距離マップ: 共通距離 PSO(LocalShadowRenderer の
			// ShadowDistancePipeline)とステート一致(バイアス無し・depth clip 有効・R16F+D32・面の扱い)。
			ApplyShadowCulling(desc, ShadowCullVariantOf(twoSided, mirrored));
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R16_Float;
			desc.depthFormat = rhi::TextureFormat::D32_Float;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		if (path == MaterialVertexPath::DecalOutside || path == MaterialVertexPath::DecalInside)
		{
			// デカール(Docs/Design/Decal.md): G-Buffer 0〜2 へ Load 合成。RT0 / RT2 = ストレートアルファブレンド(RT の alpha は温存 =
			// baseColor.a のシェーディングモデルの印を壊さない)、RT2 は RG(粗さ / 金属)だけ(b/a のクリアコートには触らない)。
			// RT1(oct 法線)はハードウェアで混ぜられない = PS が混ぜて全書き。深度は read-only(書かない)。
			for (const uint32_t target : { 0u, 2u })
			{
				desc.blend[target].blendEnable = true;
				desc.blend[target].srcColor = rhi::BlendFactor::SrcAlpha;
				desc.blend[target].dstColor = rhi::BlendFactor::InvSrcAlpha;
				desc.blend[target].colorOp = rhi::BlendOp::Add;
				desc.blend[target].srcAlpha = rhi::BlendFactor::Zero;
				desc.blend[target].dstAlpha = rhi::BlendFactor::One;
				desc.blend[target].alphaOp = rhi::BlendOp::Add;
			}
			desc.blend[2].writeMask = 0x3;
			if (path == MaterialVertexPath::DecalOutside)
			{
				desc.raster.cullMode = rhi::CullMode::Back;
				desc.depthStencil.depthTestEnable = true;
				desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual; // reverse-Z
			}
			else
			{
				desc.raster.cullMode = rhi::CullMode::Front;
				desc.depthStencil.depthTestEnable = false;
			}
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 3;
			desc.colorFormats[0] = kGBufferBaseColorFormat;
			desc.colorSrgb[0] = kGBufferBaseColorSrgb;
			desc.colorFormats[1] = kGBufferNormalFormat;
			desc.colorFormats[2] = kGBufferRoughnessMetallicFormat;
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		if (path == MaterialVertexPath::WaterForward)
		{
			// 水面 forward(準不透明): 深度書き Greater + RT0 = SceneColorHdr、RT1 = velocity(R16G16F)。ブレンドなし。
			desc.raster.cullMode = rhi::CullMode::Back;
			desc.raster.frontCounterClockwise = !mirrored;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
			desc.numColorTargets = 2;
			desc.colorFormats[0] = kSceneColorHdrFormat;
			desc.colorFormats[1] = rhi::TextureFormat::R16G16_Float; // VelocityPass と同じ
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		if (path == MaterialVertexPath::TranslucentForward || path == MaterialVertexPath::ParticleSprite
			|| path == MaterialVertexPath::ParticleMesh || path == MaterialVertexPath::ParticleRibbon)
		{
			// 半透明 forward: SceneColorHdr 1 枚 + read-only 深度(TranslucencyPass.md §3)。
			// ブレンドは premultiplied 一本(Additive は PS の alpha=0 で表現 = ステート差なし)。
			// alpha は Zero/One で SceneColorHdr の既存 alpha を温存(スカイ/雲の合成値を壊さない)。
			// 粒の板はカメラを向くので裏返らない = cull None(組み込みスプライトの PSO と同じ)。
			// 両面の半透明(TwoSided)も cull None(PS が SV_IsFrontFace + gMaterialFlags で裏面の法線を反転。LitTranslucency.md §2.4)。
			desc.raster.cullMode = (path == MaterialVertexPath::ParticleSprite || path == MaterialVertexPath::ParticleRibbon || twoSided)
				? rhi::CullMode::None : rhi::CullMode::Back;
			// 鏡映(det<0)インスタンスは三角形の巻き順が反転する = front face を逆にして裏面カリングを
			// 成立させる(mirrored バリアント。VisBuffer 経路の i1↔i2 入替と同じ意図の raster 側対応)。
			desc.raster.frontCounterClockwise = !mirrored;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = false;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual; // reverse-Z(自身は書かない)
			desc.blend[0].blendEnable = true;
			desc.blend[0].srcColor = rhi::BlendFactor::One;           // PS 出力は opacity 乗算済み
			desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].colorOp = rhi::BlendOp::Add;
			desc.blend[0].srcAlpha = rhi::BlendFactor::Zero;
			// 分離半透明の層(TranslucencyPass.md §10): a = 層の透過率(クリア 1)。alpha も premultiplied と同じ式で
			// dst.a × (1 − src.a) と蓄積し、合成が scene × a + rgb で重ねる(Additive は alpha 0 = 透過率を変えない)。
			desc.blend[0].dstAlpha = separateLayer ? rhi::BlendFactor::InvSrcAlpha : rhi::BlendFactor::One;
			desc.blend[0].alphaOp = rhi::BlendOp::Add;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = kSceneColorHdrFormat; // 分離半透明の層も同じ形式(TranslucentPass::AddSeparateLayerPass)
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = debugName;
			return _device.CreateGraphicsPipeline(desc);
		}
		{
			// 両面(Foliage.md M1)は cull None(PS が SV_IsFrontFace + gMaterialFlags で裏面の法線を反転)。
			desc.raster.cullMode = twoSided ? rhi::CullMode::None : rhi::CullMode::Back;
			desc.raster.frontCounterClockwise = !mirrored; // 鏡映は巻き順反転(TranslucentForward と同じ意図)
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
		}
		desc.numColorTargets = 4;
		desc.colorFormats[0] = kGBufferBaseColorFormat;        // baseColor
		desc.colorSrgb[0] = kGBufferBaseColorSrgb;            // RTV は sRGB(書き込みで GPU が符号化)
		desc.colorFormats[1] = kGBufferNormalFormat;           // 法線(octahedral)
		desc.colorFormats[2] = kGBufferRoughnessMetallicFormat; // roughness, metallic
		desc.colorFormats[3] = kGBufferEmissiveFormat;         // エミッシブ + マテリアル AO(GBufferEmissiveAoUnlit.md)
		desc.depthFormat = kGBufferDepthFormat;
		desc.debugName = debugName;
		return _device.CreateGraphicsPipeline(desc);
	}
}
