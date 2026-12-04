#include "MaterialBindingCache.h"
#include "TextureResidency.h"
#include "MaterialCollectionResidency.h"
#include <ZnEngine/Assets/ResMaterialParameterCollection.h>
#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnEngine/Assets/ResSubsurfaceProfile.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialTextureRef.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderIntegration/MaterialDefaultTextureSelection.h>
#include <ZnRenderIntegration/MaterialStreamingUvScale.h>
#include <ZnRenderCore/SamplerCache.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#include <algorithm>

namespace zen
{
	namespace
	{
		/**
		* テクスチャ欄が実テクスチャを持てないときに結線する既定テクスチャ(RenderTextureSystem::DefaultTexture)。
		* シェーダへ 0xFFFFFFFF(範囲外の bindless index)を渡さない。
		*  - 読み込み中 / 未指定: 役割の中立値(Color・Linear = 灰、Normal = 平らな法線)
		*  - 欠落(未解決・読み込み失敗): カラー欄はマゼンタで目立たせる(Retail は中立値)。法線欄は陰影を壊さないよう平ら
		*/
#if defined(ZEN_BUILD_RETAIL)
		constexpr bool kRetailBuild{ true };
#else
		constexpr bool kRetailBuild{ false };
#endif

		[[nodiscard]] uint32_t DefaultTextureRef(const RenderTextureSystem& textures, const MaterialProductTexture& ref, const bool missing)
		{
			// サンプラ 0 = SamplerCache の既定 LinearWrap(1x1 なのでアドレスモードは効かない)。
			return PackMaterialTextureRef(textures.GetDefaultTextureSrv(
				SelectMaterialDefaultTexture(ref.kind, missing, kRetailBuild, ref.dimension)), 0);
		}

		void WriteTextureRef(std::vector<std::byte>& block, const MaterialProductTexture& ref, const uint32_t packed)
		{
			std::memcpy(block.data() + ref.offsetInBlock, &packed, sizeof(packed));
		}

		[[nodiscard]] bool IsDefaultTextureSrv(const RenderTextureSystem& textures, const uint32_t srv)
		{
			for (uint8_t index{ 0 }; index < static_cast<uint8_t>(RenderTextureSystem::DefaultTexture::Count); ++index)
			{
				if (textures.GetDefaultTextureSrv(static_cast<RenderTextureSystem::DefaultTexture>(index)) == srv)
				{
					return true;
				}
			}
			return false;
		}
	}

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialBinding, Info, All);

	namespace
	{
		/**
		* マテリアルテクスチャの異方性フィルタ段数(1 = トライリニア、2..16 = 異方性)。bind 時に読まれて
		* サンプラ記述へ入るので、変更は次の結線(マテリアル reload / Invalidate)から反映される。
		*/
		// 既定 8(2026-11-28。それまで 1): 斜めから見る面(地面・視線に沿った壁)が鮮明になる。テクスチャストリーミングの見積もりは面の向きを
		// 見ずに mip を要求するので、異方性なしだと「常駐しているのに GPU が読まない細かい mip」が増える(VideoMemoryBudget.md §8.5)。
		// GPU の時間は Venice の 3 視点で +0.10〜0.11 ms(1920x1080・約 1%)。
		CVarInt GCVarMaterialMaxAnisotropy(u8"r.Material.MaxAnisotropy", 8,
			u8"マテリアルテクスチャの異方性フィルタ段数(1=トライリニア/2..16=異方性。既定 8)。変更は次フレームに全材質へ反映");

		/**
		* サンプラ設定の世代。CVar が変わるたびに進み、各 MaterialBindingCache がフレーム先頭で
		* 自分の世代と比較して結線を破棄する(結線は複数シーンに 1 つずつあるので、通知ではなく世代比較で伝える)。
		*/
		std::atomic<uint32_t> GSamplerSettingsGeneration{ 1 };

		struct SamplerSettingsHook final
		{
			SamplerSettingsHook()
			{
				GCVarMaterialMaxAnisotropy.SetOnChanged([](const CVarInt&)
					{
						GSamplerSettingsGeneration.fetch_add(1, std::memory_order::relaxed);
					});
			}
		};
		SamplerSettingsHook GSamplerSettingsHook{};

		[[nodiscard]] rhi::SamplerAddressMode ToSamplerAddress(TextureAddress address)
		{
			switch (address)
			{
			case TextureAddress::Clamp:  return rhi::SamplerAddressMode::Clamp;
			case TextureAddress::Mirror: return rhi::SamplerAddressMode::Mirror;
			case TextureAddress::Wrap:
			default:                     return rhi::SamplerAddressMode::Wrap;
			}
		}

		/**
		* テクスチャ参照 1 欄のサンプラ記述(U/V のアドレスモード + フィルタ)。filterOverride は
		* MaterialProductTexture::filterOverride(0 = Linear + 全体の異方性設定 / 1 = Linear / 2 = Nearest / 3 = Nearest・mip 0 のみ)。
		*/
		[[nodiscard]] rhi::SamplerDesc MakeMaterialSamplerDesc(TextureAddress addressU, TextureAddress addressV,
			uint8_t filterOverride)
		{
			rhi::SamplerDesc desc{ SamplerCache::DefaultDesc() };
			desc.addressU = ToSamplerAddress(addressU);
			desc.addressV = ToSamplerAddress(addressV);
			desc.addressW = desc.addressU;
			if (filterOverride == 2u || filterOverride == 3u)
			{
				desc.minFilter = rhi::SamplerFilter::Point;
				desc.magFilter = rhi::SamplerFilter::Point;
				desc.mipFilter = rhi::SamplerFilter::Point;
				desc.maxAnisotropy = 1; // 異方性は min/mag/mip の指定を無視するので必ず切る
				if (filterOverride == 3u)
				{
					desc.maxLod = 0.0f; // mip を使わない(常に元画像から最近傍)
				}
				desc.debugName = u8"MaterialSampler";
				return desc;
			}
			const int32_t anisotropy{ filterOverride == 1u ? 1 : GCVarMaterialMaxAnisotropy.Get() };
			desc.maxAnisotropy = static_cast<uint8_t>(anisotropy < 1 ? 1 : (anisotropy > 16 ? 16 : anisotropy));
			desc.debugName = u8"MaterialSampler";
			return desc;
		}
	}

	MaterialBindingCache::MaterialBindingCache(ResourceManager& resources, TextureResidency& textures,
		MaterialSystem& materials, MaterialShaderCache& shaders, SamplerCache& samplers,
		MaterialCollectionResidency& collections, MaterialCollectionBuffer& collectionBuffer,
		SubsurfaceProfileTable& subsurfaceProfiles)
		: _resources{ resources }
		, _textures{ textures }
		, _materials{ materials }
		, _shaders{ shaders }
		, _samplers{ samplers }
		, _collections{ collections }
		, _collectionBuffer{ collectionBuffer }
		, _subsurfaceProfileTable{ subsurfaceProfiles }
		, _samplerSettingsGeneration{ GSamplerSettingsGeneration.load(std::memory_order::relaxed) }
	{
	}

	void MaterialBindingCache::CollectSamplerSettingsChanges(std::vector<Guid>& outInvalidated)
	{
		const uint32_t current{ GSamplerSettingsGeneration.load(std::memory_order::relaxed) };
		if (current == _samplerSettingsGeneration)
		{
			return;
		}
		_samplerSettingsGeneration = current;
		outInvalidated.reserve(outInvalidated.size() + _bindings.size());
		for (const auto& [guid, binding] : _bindings)
		{
			outInvalidated.push_back(guid);
		}
		// 結線(パラメータブロックのサンプラ index)を捨てる。PSO は SourceHash キーのキャッシュで共有されるので
		// 再結線は安価(ブロック登録 + サンプラ解決のみ)。
		_bindings.clear();
		_dynamic.clear(); // 次の Resolve で登録位置が変わる(古い位置は追跡しない)
	}

	MaterialBindingCache::~MaterialBindingCache()
	{
		for (auto& [guid, state] : _bindingStates)
		{
			ReleaseHolds(state.heldTextures);
		}
		for (auto& [guid, superseded] : _superseded)
		{
			ReleaseHolds(superseded.heldTextures);
		}
		ReleaseHolds(_deferredHoldReleases); // 再焼きで外した保持(次の同期を待たずに破棄される場合)
	}

	void MaterialBindingCache::ReleaseHolds(std::vector<RenderAssetKey>& held)
	{
		for (const RenderAssetKey& key : held)
		{
			_textures.RemoveGenerationHold(key);
		}
		held.clear();
	}

	MeshMaterialBinding MaterialBindingCache::Resolve(const Guid& guid, const ResMaterial& material)
	{
		// 材質の新しい世代(再ロード)が来た = 今の結線は旧い組へ(完全なら保持)。
		if (const auto state{ _bindingStates.find(guid) }; state != _bindingStates.end() && state->second.generation != material.Generation())
		{
			(void)Invalidate(guid);
		}
		if (!_bindings.contains(guid))
		{
			// 作成中の状態を退避する(動的インスタンスは BuildBinding の中で親を再帰的に Resolve する)。
			const bool outerIncomplete{ _patchIncomplete };
			std::vector<RenderAssetKey> outerHeld{ std::move(_patchHeld) };
			_patchIncomplete = false;
			_patchHeld = {};
			(void)BuildBinding(guid, material);
			BindingState& state{ _bindingStates[guid] };
			state.generation = material.Generation();
			state.complete = !_patchIncomplete;
			state.heldTextures = std::move(_patchHeld);
			_patchIncomplete = outerIncomplete;
			_patchHeld = std::move(outerHeld);
			if (state.complete)
			{
				// 新しい組が使える = 旧い組を手放す(旧テクスチャの世代は保持が外れて退役できる)。
				if (const auto old{ _superseded.find(guid) }; old != _superseded.end())
				{
					ReleaseHolds(old->second.heldTextures);
					_superseded.erase(old);
					ZEN_LOG(LogMaterialBinding, Info, u8"材質 {Guid} の新しい結線を採用しました(世代 {Generation}。旧い組を手放す)",
						guid.ToString().GetData(), material.Generation());
				}
			}
			else if (_superseded.contains(guid))
			{
				ZEN_LOG(LogMaterialBinding, Info, u8"材質 {Guid} の新しい結線はまだ使えません(テクスチャの表示待ち/失敗)。旧い組で描きます",
					guid.ToString().GetData());
			}
		}
		// 新しい結線がまだ完全でない(テクスチャの表示待ち・読み込み失敗)間は旧い組を返す。
		if (!_bindingStates[guid].complete)
		{
			if (const auto old{ _superseded.find(guid) }; old != _superseded.end())
			{
				return old->second.binding;
			}
		}
		return _bindings.find(guid)->second;
	}

	void MaterialBindingCache::ApplyBlockDerivedFields(MeshMaterialBinding& binding, const ResMaterial& material,
		const Span<const std::byte> block)
	{
		// 焼いたブロックから作る結線の派生値(初回の BuildBinding と個体の再焼き = SyncDynamicMaterials で共通)。
		binding.streamingTextureCount = 0;
		// レイトレースで読む値の所在(ブロック内オフセット。表の形で決まり、焼いた値には依存しない)。RT は実行時にブロックを読む。
		const auto toBinding = [](const MaterialRtSource& source)
		{
			MaterialRtSourceBinding out{};
			out.valid = source.valid;
			out.textureRefOffset = source.textureRefOffset;
			out.textureChannel = source.textureChannel;
			out.uvSet = source.uvSet;
			out.factorOffset = source.factorOffset;
			out.factorComponentCount = source.factorComponentCount;
			out.constantScale[0] = source.constantScale[0];
			out.constantScale[1] = source.constantScale[1];
			out.constantScale[2] = source.constantScale[2];
			out.vertexColor = source.vertexColor;
			return out;
		};
		binding.rtBaseColor = toBinding(material.RtSource(kMaterialRtSourceBaseColor));
		binding.rtOpacity = toBinding(material.RtSource(kMaterialRtSourceOpacity));
		binding.rtClipValue = toBinding(material.RtSource(kMaterialRtSourceClipValue));
		// 肌: パストレーサへ「肌かどうか」とプロファイルの枠番号(焼いたブロックの欄の値)を渡す。
		binding.rtSubsurface = material.UsesSubsurface();
		binding.rtSubsurfaceProfileSlot = 0;
		if (const uint32_t offset{ material.SubsurfaceProfileOffset() };
			offset != ResMaterial::kNoSubsurfaceProfileOffset && offset + sizeof(uint32_t) <= block.size())
		{
			uint32_t slot{ 0 };
			std::memcpy(&slot, block.data() + offset, sizeof(slot));
			binding.rtSubsurfaceProfileSlot = static_cast<uint8_t>(slot & 0xFFu);
		}
		// テクスチャストリーミングの要求先(見積もりがインスタンスの距離からここへ要求を出す)。
		// 上限を超えた分は要求が届かず mip tail のままになるので、全 mip 常駐に固定する。
		{
			const Span<const MaterialProductTexture> textures{ material.Textures() };
			for (const MaterialProductTexture& ref : textures)
			{
				if (ref.offsetInBlock + sizeof(uint32_t) > block.size())
				{
					continue;
				}
				uint32_t packed{ rhi::InvalidBindlessIndex };
				std::memcpy(&packed, block.data() + ref.offsetInBlock, sizeof(packed));
				if (packed == rhi::InvalidBindlessIndex)
				{
					continue;
				}
				const uint32_t srv{ UnpackMaterialTextureSrv(packed) };
				if (IsDefaultTextureSrv(_textures.System(), srv)
					|| ref.dimension == static_cast<uint8_t>(MaterialTextureDimension::Cube))
				{
					continue; // 既定テクスチャ(1x1 常駐)・キューブ(全 mip 常駐)はストリーミングしない
				}
				if (binding.streamingTextureCount < MeshMaterialBinding::kMaxStreamingTextures)
				{
					binding.streamingTextureUvMasks[binding.streamingTextureCount] = ref.uvSetMask;
					// UV の倍率(タイリング): 定数の部分 × パラメータの値(焼いたブロックから = インスタンスの上書きに追従)。
					binding.streamingTextureInvUvScales[binding.streamingTextureCount] = MaterialStreamingInvUvScale(ref, block);
					binding.streamingTextureSrvs[binding.streamingTextureCount++] = srv;
				}
				else
				{
					_textures.RequestAllMipsClamped(srv); // クランプは通る = 揃うまで粗いだけ(非同期・予算で受け入れ判定)
				}
			}
		}
	}

	bool MaterialBindingCache::SelectPipelines(const Guid& guid, const ResMaterial& material, MeshMaterialBinding& binding)
	{
		// WPO(生成 VS)を持つマテリアルは G-Buffer/シャドウ系 PSO の VS を cook 産へ差し替える。
		binding.usesVertexStage = material.UsesVertexStage();
		const Span<const std::byte> vertexShader{ material.VertexShader() };
		// RT のヒット面を焼く CS(全ブレンドモード。RtSurfaceBake.md)。DXIL は下の EvictCpuBulk で解放されるのでここで PSO 化する。
		// 焼くのは RtSurfaceBakeCache(RT のシーンが使うマテリアルだけ、paramOffset のブロックで)。
		if (material.HasSurfaceBakeShader())
		{
			binding.rtSurfaceBakePipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.SurfaceBakeShader(), MaterialVertexPath::SurfaceBake);
			binding.rtSurfaceContextReads = material.SurfaceContextReads();
		}

		// ---- 半透明(Translucent/Additive)と SingleLayerWater: forward PSO だけを結線し、
		//      G-Buffer 系は作らない(pipeline を無効のままにする = MeshFeature が GBuffer/シャドウ
		//      提出をスキップし、MeshletPathSupported が false へ倒れる。TranslucencyPass.md §5)。
		//      水は通常メッシュに貼られても安全: 生成 PS(OceanWaterPixelStage)がスロット magic
		//      不一致で診断マゼンタを返す(bindless の誤参照へ踏み込まない)。海(OceanFeature)側は
		//      この binding の forwardPipeline / paramOffset を SyncOcean 経由で流用する。
		if (material.IsDecal())
		{
			// デカール(Docs/Design/Decal.md): 箱の外 / 中の 2 本だけを結線(forward chunk = デカールの PS)。メッシュの経路は作らない
			// (pipeline 無効 = メッシュに貼られても G-Buffer・影・半透明のどのリストにも載らない)。cook 失敗 = 無効のまま = 描かない。
			binding.decal = true;
			binding.decalOutsidePipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::DecalOutside);
			binding.decalInsidePipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::DecalInside);
			return false;
		}
		if (material.IsWater())
		{
			// 水面: WaterForward(深度 + velocity MRT)の PSO だけを結線。cook 失敗 = 無効のまま(海側が組み込み
			// 既定水面へ倒す。通常メッシュに貼られた場合は Water リストで診断マゼンタ)。
			binding.water = true;
			binding.forwardPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::WaterForward, vertexShader);
			// 影の受光面の印(WPO の水 = 同じ生成 VS で変位後の面を印す。DXIL は下で解放されるのでここで作る)。
			if (binding.usesVertexStage)
			{
				binding.shadowReceiverMarkPipeline = _shaders.GetOrCreateShadowReceiverMark(material.SourceHash(), vertexShader);
			}
			return false;
		}
		if (material.IsTranslucent())
		{
			binding.translucent = true;
			// 両面の半透明は cull None の PSO + PS の裏面法線反転(push の gMaterialFlags bit0。LitTranslucency.md §2.4)。
			binding.twoSided = material.TwoSided();
			// DOF 後の合成(分離半透明。TranslucencyPass.md §10): 別の層へ描く PSO(alpha = 透過率の蓄積)を選ぶ。
			binding.translucentAfterDof = material.TranslucencyAfterDof();
			// 生成失敗/空は DefaultPipeline(TranslucentForward)= マゼンタ 50% で描画継続。
			// 鏡映バリアントは**ここで同時作成**する(DXIL は下の EvictCpuBulk で解放されるため遅延不可)。
			binding.forwardPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::TranslucentForward, vertexShader,
				/*mirrored*/ false, binding.twoSided, binding.translucentAfterDof);
			binding.forwardMirroredPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::TranslucentForward, vertexShader,
				/*mirrored*/ true, binding.twoSided, binding.translucentAfterDof);
			if (!binding.forwardPipeline.IsValid())
			{
				binding.forwardPipeline = _shaders.DefaultPipeline(MaterialVertexPath::TranslucentForward);
				binding.forwardMirroredPipeline =
					_shaders.DefaultPipeline(MaterialVertexPath::TranslucentForward, /*mirrored*/ true);
			}
			// 影の受光面の印(WPO の半透明 = 同じ生成 VS で変位後の面を印す。ShadowReceiverReprojectionGpuFit.md §7)。
			if (binding.usesVertexStage)
			{
				binding.shadowReceiverMarkPipeline = _shaders.GetOrCreateShadowReceiverMark(material.SourceHash(), vertexShader);
			}
			// エフェクトの粒用 PSO も同時に作る(DXIL は下で解放される)。粒用 PS が無い旧 cooked は無効のまま。
			if (material.HasParticlePixelShader())
			{
				binding.particlePipeline = _shaders.GetOrCreate(material.SourceHash(),
					material.ParticlePixelShader(), MaterialVertexPath::ParticleSprite, Span<const std::byte>{},
					/*mirrored*/ false, /*twoSided*/ false, binding.translucentAfterDof);
				binding.particleMeshPipeline = _shaders.GetOrCreate(material.SourceHash(),
					material.ParticlePixelShader(), MaterialVertexPath::ParticleMesh, Span<const std::byte>{},
					/*mirrored*/ false, /*twoSided*/ false, binding.translucentAfterDof);
				binding.particleRibbonPipeline = _shaders.GetOrCreate(material.SourceHash(),
					material.ParticlePixelShader(), MaterialVertexPath::ParticleRibbon, Span<const std::byte>{},
					/*mirrored*/ false, /*twoSided*/ false, binding.translucentAfterDof);
			}
			return false;
		}

		// 生成シェーダを持つマテリアルは PSO を hash で共有解決。無し(既定/palette/v1)は DefaultPipeline。
		// 鏡映(det<0)インスタンス用の winding 反転バリアントも**同時作成**する(DXIL は下の
		// EvictCpuBulk で解放されるため、収集時の遅延生成は不可)。
		// 両面(product flags bit0)は raster PSO を cull None で作る(PSO キーの次元。Foliage.md M1)。
		binding.twoSided = material.TwoSided();
		binding.pipeline = _shaders.GetOrCreate(
			material.SourceHash(), material.PixelShader(), MaterialVertexPath::Standard, vertexShader,
			/*mirrored*/ false, binding.twoSided);
		binding.mirroredPipeline = _shaders.GetOrCreate(
			material.SourceHash(), material.PixelShader(), MaterialVertexPath::Standard, vertexShader,
			/*mirrored*/ true, binding.twoSided);
		// VisBuffer リゾルブ PSO: 既定マテリアル=共有既定 / 生成マテリアル=cook 済み resolve PS。
		// resolve PS を持たない旧 cook は**無効のまま**(既定へフォールバックすると誤評価になるため。
		// MeshletPathSupported がレガシー経路へ落とす)。WPO はリゾルブが位置を復元できないため
		// MeshletPathSupported が除外する(ここで PSO を作っても使われない=作らない判断はしない。
		// フラグ側で一元管理)。
		// チャンクの**存在**判定は Has*()(ロード時確定フラグ)で行う — バイト列の empty() は
		// EvictCpuBulk 後に偽陽性になり「既定マテリアル/不透明縮退」へ黙って倒れるため使わない。
		if (!material.HasPixelShader())
		{
			binding.resolvePipeline = _shaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
		}
		else if (material.HasResolveShader() && material.ResolveWritesSrgbBaseColor())
		{
			binding.resolvePipeline = _shaders.GetOrCreate(
				material.SourceHash(), material.ResolveShader(), MaterialVertexPath::VisBufferResolve);
		}
		else if (material.HasResolveShader())
		{
			// 旧 cooked のリゾルブ(ベースカラーを線形のまま書く。G-Buffer は sRGB = 暗くずれる)は使わない = 無効のまま
			// (MeshletPathSupported がレガシー描画へ落とす。レガシーは RTV で書く = GPU が符号化する = 正しい色)。再 cook で直る。
			static bool warned{ false };
			if (!warned)
			{
				warned = true;
				ZEN_LOG(LogMaterialBinding, Warning, u8"材質 {Guid} の VisBuffer リゾルブは旧 cook です(ベースカラーを sRGB で書かない)。"
					u8"再 cook されるまで、この印の無いマテリアルはレガシー描画で描きます", guid.ToString().GetData());
			}
		}
		// シャドウ depth の per-material PSO。Masked = マスク評価 PS(+WPO なら生成 VS)、
		// Opaque+WPO = 生成 VS のみの depth-only(PS 空を GetOrCreate が許す)。どちらでもない場合は
		// 無効のまま(シャドウはパス側の共通 depth PSO=従来)。
		binding.masked = material.BlendMode() == MaterialBlendMode::Masked;
		if ((binding.masked && material.HasShadowPixelShader())
			|| (binding.usesVertexStage && !binding.masked))
		{
			// 生成失敗時は GetOrCreate が DefaultPipeline(ShadowDepth)=無効を返す = 不透明縮退。
			// 片面マテリアルは表面だけが影を落とす(鏡映インスタンスは巻き順反転の別 PSO)。両面は cull None。
			binding.shadowPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowPixelShader(), MaterialVertexPath::ShadowDepth, vertexShader, /*mirrored*/ false, binding.twoSided);
			binding.shadowMirroredPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowPixelShader(), MaterialVertexPath::ShadowDepth, vertexShader, /*mirrored*/ true, binding.twoSided);
		}
		// ポイントライト距離マップ PSO(Masked または WPO。cook が同条件で距離 PS を焼いている)。
		if ((binding.masked || binding.usesVertexStage) && material.HasShadowDistancePixelShader())
		{
			binding.shadowDistancePipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowDistancePixelShader(), MaterialVertexPath::ShadowDistance, vertexShader, /*mirrored*/ false, binding.twoSided);
			binding.shadowDistanceMirroredPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowDistancePixelShader(), MaterialVertexPath::ShadowDistance, vertexShader, /*mirrored*/ true, binding.twoSided);
		}
		// Masked の VisBuffer マスクラスタ PSO(エンジン MS + cook 産マスク評価 PS のメッシュ PSO)。
		// 無効(旧 cook)なら MeshletPathSupported が false へ倒れレガシー描画のまま。
		if (binding.masked && material.HasVisBufferMaskPixelShader())
		{
			binding.visBufferMaskPipeline = _shaders.GetOrCreate(
				material.SourceHash(), material.VisBufferMaskPixelShader(), MaterialVertexPath::VisBufferMask,
				Span<const std::byte>{}, /*mirrored*/ false, binding.twoSided);
			// メッシュレット影の Masked(同じマスク評価 PS を色ターゲット無しの影の PSO に付ける)。
			binding.meshletShadowMaskPipeline = _shaders.GetOrCreate(
				material.SourceHash(), material.VisBufferMaskPixelShader(), MaterialVertexPath::MeshletShadowMask,
				Span<const std::byte>{}, /*mirrored*/ false, binding.twoSided);
		}
		return true;
	}

	bool MaterialBindingCache::RequestPipelines(const Guid& guid, const ResMaterial& material)
	{
		// PSO を選ぶ部分だけを「作らない」状態で走らせる: キャッシュに無い物は MaterialShaderCache が生成の要求を積む。
		_shaders.BeginDeferredCreation();
		if (material.HasInstanceRoot())
		{
			// 根を持つマテリアルは、結線の時に根を先に結線する(BuildBinding)。根の PSO もここで頼んでおく。
			const ResMaterial* const root{ material.InstanceRoot() };
			if (root != nullptr && !_bindings.contains(material.InstanceRootId()))
			{
				MeshMaterialBinding rootProbe{};
				(void)SelectPipelines(material.InstanceRootId(), *root, rootProbe);
			}
		}
		MeshMaterialBinding probe{};
		(void)SelectPipelines(guid, material, probe);
		return _shaders.EndDeferredCreation() == 0;
	}

	MeshMaterialBinding MaterialBindingCache::FindOrRequest(const Guid& guid, const ResMaterial& material, bool& outPending)
	{
		outPending = false;
		if (_deferPipelines)
		{
			// 結線が無い(初回 / 再読み込みで新しい世代が来た)時だけ、先に PSO が揃っているかを確かめる。
			const auto state{ _bindingStates.find(guid) };
			const bool needsBuild{ !_bindings.contains(guid) || (state != _bindingStates.end() && state->second.generation != material.Generation()) };
			if (needsBuild && !RequestPipelines(guid, material))
			{
				outPending = true;
				if (std::find(_waitingOnPipelines.begin(), _waitingOnPipelines.end(), guid) == _waitingOnPipelines.end())
				{
					_waitingOnPipelines.push_back(guid);
				}
				// 待つ間に返す物: いまの結線(再読み込み中 = 前の世代の結線がまだキャッシュにある)→ 旧い組 → 既定。
				if (const auto current{ _bindings.find(guid) }; current != _bindings.end())
				{
					return current->second;
				}
				if (const auto old{ _superseded.find(guid) }; old != _superseded.end())
				{
					return old->second.binding;
				}
				return Fallback();
			}
		}
		return Resolve(guid, material);
	}

	void MaterialBindingCache::CollectPipelineReady(std::vector<Guid>& out)
	{
		if (_waitingOnPipelines.empty())
		{
			return;
		}
		// 生成が 1 つでも進んだ / 待ち行列が空(その場で作る経路が先に作った)なら、待っていた物を結び直させる。
		const uint64_t serial{ _shaders.DeferredCreationSerial() };
		if (serial == _pipelineSerialSeen && _shaders.PendingDeferredCreationCount() != 0)
		{
			return;
		}
		_pipelineSerialSeen = serial;
		out.insert(out.end(), _waitingOnPipelines.begin(), _waitingOnPipelines.end());
		_waitingOnPipelines.clear();
	}

	MeshMaterialBinding MaterialBindingCache::BuildBinding(const Guid& guid, const ResMaterial& material)
	{

		// テクスチャ参照 Guid → bindless SRV をパラメータブロックの**コピー**へ焼き込む(ResMaterial の
		// 生ブロックは不変=Engine は Renderer を知らない)。被参照テクスチャのロードはコンテナの Imports
		// 宣言経由で汎用ローダが済ませている(ResourceManager::LoadResource ⓪)。GPU 化はここで初回解決。
		// 根を持つマテリアル(cook 済みのインスタンス = MaterialInstance.md・動的インスタンス = DynamicMaterialInstance.md)は
		// 先に根を結線して PSO キャッシュ(SourceHash)を温める(根の DXIL は根の初回結線で PSO 化 → evict 済みでもここはキャッシュヒット)。
		if (material.HasInstanceRoot())
		{
			const ResMaterial* root{ material.InstanceRoot() };
			if (root != nullptr && !_bindings.contains(material.InstanceRootId()))
			{
				(void)Resolve(material.InstanceRootId(), *root);
			}
		}
		const Span<const std::byte> source{ material.ParamBlock() };
		std::vector<std::byte> block(source.begin(), source.end());
		PatchBlock(guid, material, block);
		if (material.UsesSubsurface())
		{
			// 肌の拡散の分離が要るマテリアルがこのシーンにある(無ければライティングは分離バッファを作らず SSS パスも積まない)。
			_subsurfaceProfileTable.MarkSubsurfaceMaterialBound();
		}

		// residency: DXIL は PSO 化後に EvictCpuBulk で解放している(下)。再結線(invalidation 後)は
		// 通常 PSO キャッシュ(sourceHash キー)にヒットしバイト列不要だが、キャッシュに無い permutation が
		// 要る稀ケース(デバイス再作成等)に備え、evict 済みなら非同期再取得を蹴っておく — 今回の解決は
		// キャッシュヒット or 既定 PSO で続行し、完了後の再 invalidation で本結線へ戻る(テクスチャの
		// EnsureCpuBulk と同じ「まれな復旧経路」の割り切り)。
		// 根を持つマテリアルは DXIL を持たない(根のバイト列を見せる)ので、bulk の主体は根。
		const ResourceId materialId{ material.HasInstanceRoot() ? material.InstanceRootId() : guid };
		if (!material.HasBulkResident())
		{
			(void)_resources.EnsureCpuBulk(Span<const ResourceId>{ &materialId, 1 });
		}

		MeshMaterialBinding binding{};
		binding.paramOffset = _materials.RegisterBlock(Span<const std::byte>{ block.data(), block.size() });
		_paramBlocks[guid] = ParamBlock{ binding.paramOffset, static_cast<uint32_t>(block.size()) };
		if (material.IsDynamicInstance())
		{
			_dynamic[guid] = DynamicEntry{ .paramOffset = binding.paramOffset, .generation = material.DynamicGeneration() };
		}
		if (!SelectPipelines(guid, material, binding))
		{
			// メッシュの通常の経路を作らない種類(デカール・水・半透明)。
			if (binding.decal)
			{
				// デカールもテクスチャストリーミングの要求先は要る(DecalDesc へ写して、箱の画面上の大きさから要求する。
				// 無いと mip tail のまま写る)。水・半透明は今は作っていない(下の焼き直しの経路と同じ扱い)。
				ApplyBlockDerivedFields(binding, material, Span<const std::byte>{ block.data(), block.size() });
			}
			_bindings.emplace(guid, binding);
			// PSO 化済み = DXIL の CPU コピーは不要(インスタンス数に比例した常駐を消す)。
			_resources.EvictCpuBulk(materialId);
			return binding;
		}
		// 既定マテリアル(生成 PS なし)のパラメータブロックは DefaultMaterialParams(=GpuMaterial 32B)
		// レイアウト。パストレーサのヒットシェーディングがフル PBR を読める(生成シェーダは近似のみ)。
		binding.rtDefaultMaterialLayout = !material.HasPixelShader();
		// ShaderComplexity デバッグビューの材料。EvictCpuBulk でバイト列を落とす**前**に長さだけ拾う
		// (PSO 化後は DXIL の CPU コピーを持たない方針なので、ここが唯一の取得点)。
		binding.shaderCostDwords = static_cast<uint32_t>(material.PixelShader().size() / sizeof(uint32_t));
		ApplyBlockDerivedFields(binding, material, Span<const std::byte>{ block.data(), block.size() });
		// 登録は attach/編集時のみ(append-only)。GPU 反映は RenderPipeline がフレーム先頭で積む
		// MaterialSystem::Flush(追記分だけの CopyBuffer パス)が行う。容量拡張でバッファが再生成
		// されても、描画側(MeshFeature)は SRV を record 時に毎フレーム pull するので安全。
		_bindings.emplace(guid, binding);
		// PSO 化済み = DXIL の CPU コピーは不要(インスタンス数に比例した常駐を消す)。
		// パラメータブロック/表/sourceHash は残る(ResMaterial::EvictBulk はシェーダバイトのみ落とす)。
		_resources.EvictCpuBulk(materialId);
		return binding;
	}

	void MaterialBindingCache::PatchBlock(const Guid& guid, const ResMaterial& material, std::vector<std::byte>& block)
	{
		const Span<const MaterialProductTexture> textureRefs{ material.Textures() };
		for (size_t textureIndex{ 0 }; textureIndex < textureRefs.size(); ++textureIndex)
		{
			const MaterialProductTexture& ref{ textureRefs[textureIndex] };
			// offsetInBlock の範囲は ResMaterial::LoadProduct が全件検証済み(ここは有効性だけ見る)。
			// 実効 Guid = 動的インスタンスの上書き(SetTextureParameterValue)があればそれ、無ければ product の参照。
			const Guid textureGuid{ material.EffectiveTexture(textureIndex) };
			if (!textureGuid.IsValid())
			{
				WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, /*missing*/ true)); // 未指定 = 欠落扱い
				continue;
			}
			// material の Ready(Hard 閉包込み)後に結線されるため通常はヒットする。動的インスタンスの上書き・パス後着の
			// 参照は未ロードのことがあり、下で読み込みを要求して、使えるようになったら引き直す(DynamicMaterialInstance.md §5)。
			const ResourceId textureId{ textureGuid };
			if (ref.dimension == static_cast<uint8_t>(MaterialTextureDimension::Cube))
			{
				PatchCubeTexture(guid, material, ref, textureGuid, block);
				continue;
			}
			const TResourcePtr<ResTexture> texture{ _resources.TryGet<ResTexture>(textureId) };
			// マテリアルのテクスチャはサンプルが ZenMaterial のクランプを通る = ストリーミング対象にしてよい。
			// 動的インスタンスの上書きテクスチャは全 mip の常駐要求を結び付ける(焼き直しのたびに要求先一覧が変わりうるため)。
			bool provisional{ false };
			RenderAssetKey usedKey{};
			const uint32_t srv{ texture ? _textures.EnsureWithFallback(*texture, material.IsDynamicInstance()
				? TextureResidency::MipUse::AllMipsClamped
				: TextureResidency::MipUse::OnDemand, provisional, &usedKey) : rhi::InvalidBindlessIndex };
			if (srv == rhi::InvalidBindlessIndex || provisional)
			{
				_patchIncomplete = true; // 表示待ち / 旧世代の代用 / 読み込み失敗 = この結線はまだ採用しない
			}
			if (srv != rhi::InvalidBindlessIndex)
			{
				_textures.AddGenerationHold(usedKey); // 焼き込んだ世代を結線の寿命の間保持する
				_patchHeld.push_back(usedKey);
			}
			if (provisional)
			{
				// 再ロード中: 旧世代で描き、新しい世代が表示できたら結線を引き直す(表示待ちと同じ記録)。
				RegisterWaitingOnTexture(textureGuid, guid, material);
			}
			if (srv == rhi::InvalidBindlessIndex && texture && texture->CanReadMip())
			{
				// 表示待ち(ピクセルを非同期に読み込み中)= 既定値で描き、表示できたら結線を引き直す(代替テクスチャの扱い)。
				RegisterWaitingOnTexture(textureGuid, guid, material);
				// 読み込みが失敗で確定していれば欠落(表示待ちのままではない)。
				WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, _textures.System().HasFailed(usedKey)));
				continue;
			}
			if (srv == rhi::InvalidBindlessIndex)
			{
				// 資源が未ロード: 読み込みを要求し(冪等)、要求**後**の状態で「読み込み中」と「欠落」を分ける。
				// 動的インスタンスの上書き・パス後着の参照はここへ来る。どちらも使えるようになったら引き直す
				// (通常マテリアル = 待ちの表、個体 = MarkDynamicInstancesUsingTexture。DynamicMaterialInstance.md §5)。
				bool loading{ false };
				if (!texture)
				{
					_resources.RequestRoots(Span<const ResourceId>{ &textureId, 1 });
					const ResourceState state{ _resources.GetState(textureId) };
					loading = state == ResourceState::Queued || state == ResourceState::Loading
						|| state == ResourceState::PayloadReady;
					RegisterWaitingOnTexture(textureGuid, guid, material);
				}
				if (texture && !texture->HasBulkResident())
				{
					// Evict 済みで GPU キャッシュも無い稀ケース(device loss 等): bulk を非同期再取得する
					// (W4。完了後の再結線は次の invalidation/reload イベント時=まれな復旧経路なので許容)。
					(void)_resources.EnsureCpuBulk(Span<const ResourceId>{ &textureId, 1 });
				}
				if (loading)
				{
					WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, /*missing*/ false));
					continue;
				}
				// どの参照がどの段で落ちているかの一次情報(エディタの Output Log へ転送される)。
				ZEN_LOG(LogMaterialBinding, Warning,
					u8"テクスチャ未解決: material={MatLow}, texture={TexLow}(パス未登録 or ロード失敗。後着パスで再解決予定)",
					guid.low, textureGuid.low);
				WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, /*missing*/ true));
				continue;
			}
			// 実効アドレスモード(override が Inherit ならアセット既定 ResTexture::AddressMode)+ フィルタ設定から
			// 動的サンプラ(SamplerCache。記述ごとに共有)を解決し、SRV index と一緒に 1 欄へパックする
			// (MaterialTextureRef.h: 下位 24bit=SRV / 上位 8bit=サンプラ)。解決は bind 時のここ = cook は
			// テクスチャ asset を開かない(Reference 依存のまま。AssetSystemV2 §6)。サンプラはデータ bit のみを
			// 流れる = 生成ソース/SourceHash/PSO 不変。invalid SRV は上で既定テクスチャを書いて抜けている。
			const TextureAddress effectiveAddress{ ref.addressOverride != 0
				? static_cast<TextureAddress>(ref.addressOverride - 1)
				: texture->AddressMode() };
			// V は 0 = U と同じ(旧 product 互換)。
			const TextureAddress effectiveAddressV{ ref.addressOverrideV != 0
				? static_cast<TextureAddress>(ref.addressOverrideV - 1)
				: effectiveAddress };
			const uint32_t samplerIndex{ _samplers.GetOrCreate(
				MakeMaterialSamplerDesc(effectiveAddress, effectiveAddressV, ref.filterOverride)) };
			ZEN_ASSERT(samplerIndex < kMaterialTextureSamplerMax);
			WriteTextureRef(block, ref, PackMaterialTextureRef(srv, samplerIndex));
			// GPU 化済み = CPU ピクセルは不要(upload は staging へ同期 memcpy 済み=fence 待ち不要)。
			// GPU 実体はリソース自身が所有し全シーン共有なので、evict は無条件で安全
			// (再アップロードという概念が無い。identity/ヘッダ/ChunkRef は常駐のまま=EnsureCpuBulk で復元可)。
			_resources.EvictCpuBulk(textureId);
		}
#if !ZEN_BUILD_RETAIL
		// テクスチャ欄に無効な参照を残さない(シェーダは欄を無検査でサンプルする)。上のどの経路も必ず書く。
		for (const MaterialProductTexture& ref : textureRefs)
		{
			uint32_t packed{ 0 };
			std::memcpy(&packed, block.data() + ref.offsetInBlock, sizeof(packed));
			ZEN_ASSERT_MSG(packed != rhi::InvalidBindlessIndex, u8"マテリアルのテクスチャ欄に無効な参照が残った");
		}
#endif

		// Material Parameter Collection 参照 → 「コレクションバッファの SRV + レジスタ index」を焼き込む
		// (MaterialParameterCollection.md。テクスチャと同じ流儀: 生成 Slang は uint 欄を loadCollectionParameter で読む)。
		// コレクションは material の Hard import なので Ready 後は通常ロード済み。未ロード/未知のパラメータ名は
		// 0xFFFFFFFF のまま = シェーダが 0 を返す(値の欠落は決定的)。
		for (const MaterialProductCollectionRef& ref : material.Collections())
		{
			if (!ref.collection.IsValid())
			{
				continue;
			}
			const TResourcePtr<ResMaterialParameterCollection> collection{
				_resources.TryGet<ResMaterialParameterCollection>(ResourceId{ ref.collection }) };
			if (!collection || !collection->IsLoaded())
			{
				ZEN_LOG(LogMaterialBinding, Warning,
					u8"Material Parameter Collection 未解決: material={MatLow}, collection={ColLow}(パス未登録 or ロード失敗。後着パスで再解決予定)",
					guid.low, ref.collection.low);
				continue;
			}
			const std::u8string_view parameterName{ material.Name(ref.parameterName) };
			const ResMaterialParameterCollection::Parameter* parameter{
				collection->FindParameter(StringView{ parameterName.data(), parameterName.size() }) };
			if (parameter == nullptr)
			{
				ZEN_LOG(LogMaterialBinding, Warning,
					u8"Material Parameter Collection: パラメータが見つかりません(material={MatLow}, collection={ColLow})。0 で描きます",
					guid.low, ref.collection.low);
				continue;
			}
			const uint32_t baseRegister{ _collections.Ensure(collection) };
			const uint32_t srv{ _collectionBuffer.SrvIndex() };
			if (baseRegister == MaterialCollectionBuffer::kInvalidRegister || srv == rhi::InvalidBindlessIndex)
			{
				continue; // 容量溢れ/バッファ無し(警告は residency 側)
			}
			const uint32_t packed{ PackMaterialCollectionRef(srv, baseRegister + parameter->registerIndex) };
			std::memcpy(block.data() + ref.offsetInBlock, &packed, sizeof(packed));
		}

		// サブサーフェスのプロファイルの枠番号(SubsurfaceScattering.md §8.1)。欄の位置は ResMaterial のロード時に検証済み。
		// 生成 Slang はこの欄を evalSubsurfaceProfile で読み、G-Buffer2 の b へ書く。
		if (const uint32_t offset{ material.SubsurfaceProfileOffset() };
			offset != ResMaterial::kNoSubsurfaceProfileOffset && offset + sizeof(uint32_t) <= block.size())
		{
			const uint32_t slot{ ResolveSubsurfaceProfileSlot(guid, material) };
			std::memcpy(block.data() + offset, &slot, sizeof(slot));
		}
	}

	namespace
	{
		[[nodiscard]] SubsurfaceProfileGpu ToSubsurfaceProfileGpu(const SubsurfaceProfileData& data)
		{
			SubsurfaceProfileGpu gpu{};
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				gpu.diffusionDistance[i] = data.diffusionDistance[i];
				gpu.boundaryBleed[i] = data.boundaryBleed[i];
				gpu.transmissionTint[i] = data.transmissionTint[i];
			}
			gpu.transmission = data.transmission;
			gpu.thicknessScale = data.thicknessScale;
			gpu.shadowThickness = data.shadowThickness;
			gpu.roughness0 = data.roughness0;
			gpu.roughness1 = data.roughness1;
			gpu.lobeMix = data.lobeMix;
			gpu.transmissionNormalScale = data.transmissionNormalScale;
			gpu.albedoMode = data.albedoMode;
			return gpu;
		}
	}

	uint32_t MaterialBindingCache::ResolveSubsurfaceProfileSlot(const Guid& guid, const ResMaterial& material)
	{
		const Guid profileId{ material.SubsurfaceProfile() };
		if (!profileId.IsValid())
		{
			return SubsurfaceProfileTable::kDefaultSlot; // 未指定 = 既定のプロファイル(r.SSS.*)
		}
		SubsurfaceProfileEntry& entry{ _subsurfaceProfiles[profileId] };
		const ResourceId resourceId{ profileId };
		const TResourcePtr<ResSubsurfaceProfile> profile{ _resources.TryGet<ResSubsurfaceProfile>(resourceId) };
		if (!profile || !profile->IsLoaded())
		{
			// プロファイルは material の Hard import なので通常はロード済み。動的インスタンス・パス後着ではここへ来る:
			// 読み込みを要求し、既定のプロファイルで描いて、使えるようになったら引き直す(SyncSubsurfaceProfiles)。
			if (!profile)
			{
				_resources.RequestRoots(Span<const ResourceId>{ &resourceId, 1 });
			}
			if (!material.IsDynamicInstance()
				&& std::find(entry.waitingMaterials.begin(), entry.waitingMaterials.end(), guid) == entry.waitingMaterials.end())
			{
				entry.waitingMaterials.push_back(guid);
			}
			ZEN_LOG(LogMaterialBinding, Warning,
				u8"サブサーフェスのプロファイル未解決: material={MatLow}, profile={ProfileLow}(既定のプロファイルで描き、ロード後に引き直します)",
				guid.low, profileId.low);
			return SubsurfaceProfileTable::kDefaultSlot;
		}
		if (!entry.registered)
		{
			// 枠はシーンの寿命の間持つ(手放さない)= フレーム番号による再利用の判定は関与しない。
			const uint32_t slot{ _subsurfaceProfileTable.Acquire(profileId, ToSubsurfaceProfileGpu(profile->Data()), 0) };
			if (slot == SubsurfaceProfileTable::kDefaultSlot)
			{
				// cook がプロファイルの総数を枠数以下に保つので、正規の経路では来ない。
				ZEN_LOG(LogMaterialBinding, Error,
					u8"サブサーフェスのプロファイルの枠が足りません(material={MatLow}, profile={ProfileLow})。既定のプロファイルで描きます",
					guid.low, profileId.low);
				return slot;
			}
			entry.registered = true;
			entry.generation = profile->Generation();
			return slot;
		}
		return _subsurfaceProfileTable.FindSlot(profileId);
	}

	void MaterialBindingCache::SyncSubsurfaceProfiles(std::vector<Guid>& outChanged)
	{
		for (auto& [profileId, entry] : _subsurfaceProfiles)
		{
			const TResourcePtr<ResSubsurfaceProfile> profile{
				_resources.TryGet<ResSubsurfaceProfile>(ResourceId{ profileId }) };
			if (!profile || !profile->IsLoaded())
			{
				continue;
			}
			if (entry.registered)
			{
				// 再ロード: 枠番号はそのまま、中身だけ差し替える(G-Buffer の番号・結線は変わらない)。
				if (profile->Generation() != entry.generation)
				{
					(void)_subsurfaceProfileTable.Update(profileId, ToSubsurfaceProfileGpu(profile->Data()));
					entry.generation = profile->Generation();
				}
				continue;
			}
			// 未ロードで結線した材質がある = 使えるようになったので引き直す。
			if (entry.waitingMaterials.empty() && _dynamic.empty())
			{
				continue;
			}
			for (const Guid& material : entry.waitingMaterials)
			{
				if (Invalidate(material))
				{
					outChanged.push_back(material);
				}
			}
			entry.waitingMaterials.clear();
			for (auto& [dynamicGuid, dynamicEntry] : _dynamic)
			{
				const TResourcePtr<ResMaterial> material{ _resources.TryGet<ResMaterial>(ResourceId{ dynamicGuid }) };
				if (material && material->SubsurfaceProfile() == profileId)
				{
					dynamicEntry.repatchPending = true;
				}
			}
		}
	}

	void MaterialBindingCache::PatchCubeTexture(const Guid& materialGuid, const ResMaterial& material,
		const MaterialProductTexture& ref, const Guid& textureGuid, std::vector<std::byte>& block)
	{
		// キューブ欄(TextureCube Sample)。キューブは全 mip を同期で常駐させる(ストリーミングしない = 環境マップと同じ
		// TextureResidency::EnsureCube)。未ロードは読み込みを要求して既定のキューブで描き、Ready で引き直す
		// (RenderSceneBinder がキューブの Ready でも OnTextureStateChanged を呼ぶ)。
		const ResourceId textureId{ textureGuid };
		const TResourcePtr<ResTextureCube> cube{ _resources.TryGet<ResTextureCube>(textureId) };
		if (!cube)
		{
			_resources.RequestRoots(Span<const ResourceId>{ &textureId, 1 });
			const ResourceState state{ _resources.GetState(textureId) };
			const bool loading{ state == ResourceState::Queued || state == ResourceState::Loading
				|| state == ResourceState::PayloadReady };
			RegisterWaitingOnTexture(textureGuid, materialGuid, material);
			_patchIncomplete = true;
			if (!loading)
			{
				ZEN_LOG(LogMaterialBinding, Warning,
					u8"キューブテクスチャ未解決: material={MatLow}, texture={TexLow}(型が TextureCube でない / パス未登録 / ロード失敗)",
					materialGuid.low, textureGuid.low);
			}
			WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, /*missing*/ !loading));
			return;
		}
		const uint32_t srv{ _textures.EnsureCube(*cube) };
		if (srv == rhi::InvalidBindlessIndex)
		{
			// ピクセルが読めない(bulk が退避済み等)= 欠落。bulk を取り直したら次の契機で引き直す。
			(void)_resources.EnsureCpuBulk(Span<const ResourceId>{ &textureId, 1 });
			RegisterWaitingOnTexture(textureGuid, materialGuid, material);
			_patchIncomplete = true;
			WriteTextureRef(block, ref, DefaultTextureRef(_textures.System(), ref, /*missing*/ true));
			return;
		}
		// キューブは方向で引く = アドレスモードは継ぎ目でしか効かない。既定はクランプ(override があればそれ)。
		const TextureAddress address{ ref.addressOverride != 0
			? static_cast<TextureAddress>(ref.addressOverride - 1) : TextureAddress::Clamp };
		const uint32_t samplerIndex{ _samplers.GetOrCreate(MakeMaterialSamplerDesc(address, address, ref.filterOverride)) };
		ZEN_ASSERT(samplerIndex < kMaterialTextureSamplerMax);
		WriteTextureRef(block, ref, PackMaterialTextureRef(srv, samplerIndex));
	}

	void MaterialBindingCache::RegisterWaitingOnTexture(const Guid& texture, const Guid& material, const ResMaterial& resource)
	{
		// 個体は登録しない: 引き取り側は結線を捨てて Resolve し直す = 個体ではブロックが追記される(D2 違反)。
		// 個体は MarkDynamicInstancesUsingTexture が使用中のテクスチャを走査して拾う。
		if (resource.IsDynamicInstance())
		{
			return;
		}
		std::vector<Guid>& waiting{ _materialsWaitingOnTexture[texture] };
		if (std::find(waiting.begin(), waiting.end(), material) == waiting.end())
		{
			waiting.push_back(material);
		}
	}

	void MaterialBindingCache::MarkDynamicInstancesUsingTexture(const Guid& texture)
	{
		// 資源の Ready(再ロードの新世代を含む)・失敗・GPU 常駐状態の変化の各契機で呼ばれる。追跡中の個体が
		// いま使っている(= 実効)テクスチャに一致すれば、次の SyncDynamicMaterials で世代に依らず焼き直す。
		for (auto& [guid, entry] : _dynamic)
		{
			if (entry.repatchPending)
			{
				continue;
			}
			const TResourcePtr<ResMaterial> material{ _resources.TryGet<ResMaterial>(ResourceId{ guid }) };
			if (!material)
			{
				continue;
			}
			const size_t count{ material->Textures().size() };
			for (size_t index{ 0 }; index < count; ++index)
			{
				if (material->EffectiveTexture(index) == texture)
				{
					entry.repatchPending = true;
					break;
				}
			}
		}
	}

	void MaterialBindingCache::SyncDynamicMaterials(std::vector<Guid>& outChanged)
	{
		// 前回の再焼きで外した保持を、ここ(描画側の写しを再同期した後のフレーム)で手放す。
		ReleaseHolds(_deferredHoldReleases);
		for (auto it{ _dynamic.begin() }; it != _dynamic.end();)
		{
			const TResourcePtr<ResMaterial> material{ _resources.TryGet<ResMaterial>(ResourceId{ it->first }) };
			if (!material || !material->IsDynamicInstance())
			{
				it = _dynamic.erase(it); // 資産が消えた(結線は残るが値はもう変わらない)
				continue;
			}
			if (material->DynamicGeneration() == it->second.generation && !it->second.repatchPending)
			{
				++it;
				continue;
			}
			// 値の変化(世代)またはテクスチャが使えるようになった(印)= その場で焼き直す(paramOffset 不変。D2)。
			const Guid guid{ it->first };
			const Span<const std::byte> source{ material->ParamBlock() };
			_dynamicBlockScratch.assign(source.begin(), source.end());
			_patchIncomplete = false;
			_patchHeld.clear();
			PatchBlock(guid, *material, _dynamicBlockScratch);
			(void)_materials.UpdateBlock(it->second.paramOffset,
				Span<const std::byte>{ _dynamicBlockScratch.data(), _dynamicBlockScratch.size() });
			it->second.generation = material->DynamicGeneration();
			it->second.repatchPending = false;

			// 保持の差し替え。旧い保持はすぐには外さない(描画側の写しが旧 SRV を指したまま保持が消える窓を作らない)。
			bool changed{ false };
			if (const auto state{ _bindingStates.find(guid) }; state != _bindingStates.end())
			{
				_deferredHoldReleases.insert(_deferredHoldReleases.end(),
					state->second.heldTextures.begin(), state->second.heldTextures.end());
				state->second.heldTextures = std::move(_patchHeld);
				// 旧い組で描いていた(新しい結線が未完成だった)→ 完成した = 旧い組を手放し、entity を新しい結線へ切り替える。
				const bool wasComplete{ state->second.complete };
				state->second.complete = !_patchIncomplete;
				if (!wasComplete && state->second.complete)
				{
					if (const auto old{ _superseded.find(guid) }; old != _superseded.end())
					{
						_deferredHoldReleases.insert(_deferredHoldReleases.end(),
							old->second.heldTextures.begin(), old->second.heldTextures.end());
						_superseded.erase(old);
						changed = true;
					}
				}
			}
			else
			{
				_deferredHoldReleases.insert(_deferredHoldReleases.end(), _patchHeld.begin(), _patchHeld.end());
			}
			_patchHeld = {};

			// 結線の派生値(ストリーミング要求先)も焼いたブロックから作り直す。変わったら描画側の写しを更新させる
			// (RT の所在はブロック内の位置なので焼き直しで変わらない = RT は焼き直した欄をそのまま読む)。
			if (const auto binding{ _bindings.find(guid) }; binding != _bindings.end()
				&& !binding->second.water && !binding->second.translucent)
			{
				const MeshMaterialBinding before{ binding->second };
				ApplyBlockDerivedFields(binding->second, *material,
					Span<const std::byte>{ _dynamicBlockScratch.data(), _dynamicBlockScratch.size() });
				changed = changed || before.streamingTextureCount != binding->second.streamingTextureCount
					|| !std::equal(before.streamingTextureSrvs, before.streamingTextureSrvs + before.streamingTextureCount,
						binding->second.streamingTextureSrvs)
					|| !std::equal(before.streamingTextureUvMasks, before.streamingTextureUvMasks + before.streamingTextureCount,
						binding->second.streamingTextureUvMasks)
					|| !std::equal(before.streamingTextureInvUvScales, before.streamingTextureInvUvScales + before.streamingTextureCount,
						binding->second.streamingTextureInvUvScales);
			}
			if (changed)
			{
				outChanged.push_back(guid);
			}
			++it;
		}
	}

	void MaterialBindingCache::TakeMaterialsWaitingOnTexture(const Guid& texture, std::vector<Guid>& outMaterials)
	{
		const auto it{ _materialsWaitingOnTexture.find(texture) };
		if (it == _materialsWaitingOnTexture.end())
		{
			return;
		}
		outMaterials.insert(outMaterials.end(), it->second.begin(), it->second.end());
		_materialsWaitingOnTexture.erase(it);
	}

	MeshMaterialBinding MaterialBindingCache::Fallback() const
	{
		// 位置指定の集成体初期化は使わない: resolvePipeline フィールド追加時に 2 引数目(paramOffset)が
		// resolvePipeline へ化け、「非ゼロのゴミ PSO ハンドル=IsValid() 真」で VisBuffer 経路に乗る
		// バグを踏んだ(SetPipeline の HandlePool assert + フォールバック中のインスタンスが
		// レガシー/メッシュレット両経路から消えて非表示)。名前付き代入で固定する。
		MeshMaterialBinding binding{};
		binding.pipeline = _shaders.DefaultPipeline();
		binding.mirroredPipeline = _shaders.DefaultPipeline(MaterialVertexPath::Standard, /*mirrored*/ true);
		binding.paramOffset = _materials.GetFallbackParamOffset();
		// resolvePipeline は無効のまま=フォールバック中はレガシー経路で描く(MeshletPathSupported が弾く)。
		return binding;
	}

	void MaterialBindingCache::Evict(const Guid& guid)
	{
		// 定数ブロックを返す(資産が外れた = この材質で描く結線は残っていない。描画の登録は 2 回の Update 前に外れている)。
		if (const auto block{ _paramBlocks.find(guid) }; block != _paramBlocks.end())
		{
			_materials.ReleaseBlock(block->second.offset, block->second.size);
			_paramBlocks.erase(block);
		}
		if (const auto state{ _bindingStates.find(guid) }; state != _bindingStates.end())
		{
			ReleaseHolds(state->second.heldTextures);
			_bindingStates.erase(state);
		}
		if (const auto old{ _superseded.find(guid) }; old != _superseded.end())
		{
			ReleaseHolds(old->second.heldTextures);
			_superseded.erase(old);
		}
		_bindings.erase(guid);
		_dynamic.erase(guid);
	}

	bool MaterialBindingCache::Invalidate(const Guid& guid)
	{
		const auto it{ _bindings.find(guid) };
		if (it == _bindings.end())
		{
			return false;
		}
		BindingState& state{ _bindingStates[guid] };
		if (state.complete)
		{
			// 使える組 = 次の結線が完全になるまで保持する(それまでの旧い組は置き換える)。
			SupersededBinding& old{ _superseded[guid] };
			ReleaseHolds(old.heldTextures);
			old.binding = it->second;
			old.heldTextures = std::move(state.heldTextures);
		}
		else
		{
			ReleaseHolds(state.heldTextures); // 未完成の結線は捨てる(旧い組はそのまま)
		}
		_bindingStates.erase(guid);
		_bindings.erase(it);
		_dynamic.erase(guid);
		return true;
	}
}
