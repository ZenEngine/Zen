#include "MaterialBindingCache.h"
#include "TextureResidency.h"
#include <ZnEngine/Assets/AssetId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnCore/Logging/Log.h>
#include <cstring>
#include <vector>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialBinding, Info, All);

	MaterialBindingCache::MaterialBindingCache(ResourceManager& resources, TextureResidency& textures,
		MaterialSystem& materials, MaterialShaderCache& shaders)
		: _resources{ resources }
		, _textures{ textures }
		, _materials{ materials }
		, _shaders{ shaders }
	{
	}

	MeshMaterialBinding MaterialBindingCache::Resolve(const Guid& guid, const ResMaterial& material)
	{
		if (const auto it{ _bindings.find(guid) }; it != _bindings.end())
		{
			return it->second;
		}

		// テクスチャ参照 Guid → bindless SRV をパラメータブロックの**コピー**へ焼き込む(ResMaterial の
		// 生ブロックは不変=Engine は Renderer を知らない)。被参照テクスチャのロードはコンテナの Imports
		// 宣言経由で汎用ローダが済ませている(ResourceManager::LoadResource ⓪)。GPU 化はここで初回解決。
		const Span<const std::byte> source{ material.ParamBlock() };
		std::vector<std::byte> block(source.begin(), source.end());
		for (const MaterialProductTexture& ref : material.Textures())
		{
			// offsetInBlock の範囲は ResMaterial::LoadProduct が全件検証済み(ここは有効性だけ見る)。
			if (!ref.texture.IsValid())
			{
				continue;
			}
			// material の Ready(Hard 閉包込み)後に結線されるため通常はヒットする。ミス時も要求は
			// 積まない(テクスチャは material の Hard import=欠落は cook バグとして警告に出す)。
			const AssetId textureId{ ref.texture };
			const TResourcePtr<ResTexture> texture{ _resources.TryGet<ResTexture>(textureId) };
			const uint32_t srv{ texture ? _textures.Ensure(*texture) : rhi::InvalidBindlessIndex };
			if (srv == rhi::InvalidBindlessIndex)
			{
				if (texture && !texture->HasBulkResident())
				{
					// Evict 済みで GPU キャッシュも無い稀ケース(device loss 等): bulk を非同期再取得する
					// (W4。完了後の再結線は次の invalidation/reload イベント時=まれな復旧経路なので許容)。
					(void)_resources.EnsureCpuBulk(Span<const AssetId>{ &textureId, 1 });
				}
				// どの参照がどの段で落ちているかの一次情報(エディタの Output Log へ転送される)。
				ZEN_LOG(LogMaterialBinding, Warning,
					u8"テクスチャ未解決: material={MatLow}, texture={TexLow}(パス未登録 or ロード失敗。後着パスで再解決予定)",
					guid.low, ref.texture.low);
				continue; // invalid のまま=シェーダが定数色で描く
			}
			// 実効アドレスモードを SRV index の上位 2bit(30..31。0=Wrap/1=Clamp/2=Mirror)へパックする。
			// 解決は bind 時のここ = cook はテクスチャ asset を開かない(Reference 依存のまま。AssetSystemV2 §6)。
			// override(product 行。0=Inherit/1=Wrap/2=Clamp/3=Mirror)が Inherit ならアセット既定
			// (ResTexture::AddressMode)。モードはデータ bit のみを流れる = 生成ソース/SourceHash/PSO 不変。
			// invalid SRV は上でスキップ済み = 0xFFFFFFFF はパックされずそのまま(従来挙動)。
			const uint8_t effectiveMode{ ref.addressOverride != 0
				? static_cast<uint8_t>(ref.addressOverride - 1)
				: static_cast<uint8_t>(texture->AddressMode()) };
			const uint32_t packed{ (srv & 0x3FFFFFFFu) | (static_cast<uint32_t>(effectiveMode) << 30) };
			std::memcpy(block.data() + ref.offsetInBlock, &packed, sizeof(packed));
			// GPU 化済み = CPU ピクセルは不要(upload は staging へ同期 memcpy 済み=fence 待ち不要)。
			// GPU 実体はリソース自身が所有し全シーン共有なので、evict は無条件で安全
			// (再アップロードという概念が無い。identity/ヘッダ/ChunkRef は常駐のまま=EnsureCpuBulk で復元可)。
			_resources.EvictCpuBulk(textureId);
		}

		// residency: DXIL は PSO 化後に EvictCpuBulk で解放している(下)。再結線(invalidation 後)は
		// 通常 PSO キャッシュ(sourceHash キー)にヒットしバイト列不要だが、キャッシュに無い permutation が
		// 要る稀ケース(デバイス再作成等)に備え、evict 済みなら非同期再取得を蹴っておく — 今回の解決は
		// キャッシュヒット or 既定 PSO で続行し、完了後の再 invalidation で本結線へ戻る(テクスチャの
		// EnsureCpuBulk と同じ「まれな復旧経路」の割り切り)。
		const AssetId materialId{ guid };
		if (!material.HasBulkResident())
		{
			(void)_resources.EnsureCpuBulk(Span<const AssetId>{ &materialId, 1 });
		}

		MeshMaterialBinding binding{};
		binding.paramOffset = _materials.RegisterBlock(Span<const std::byte>{ block.data(), block.size() });
		// WPO(生成 VS)を持つマテリアルは G-Buffer/シャドウ系 PSO の VS を cook 産へ差し替える。
		binding.usesVertexStage = material.UsesVertexStage();
		const Span<const std::byte> vertexShader{ material.VertexShader() };

		// ---- 半透明(Translucent/Additive)と SingleLayerWater: forward PSO だけを結線し、
		//      G-Buffer 系は作らない(pipeline を無効のままにする = MeshFeature が GBuffer/シャドウ
		//      提出をスキップし、MeshletPathSupported が false へ倒れる。TranslucencyPass.md §5)。
		//      水は通常メッシュに貼られても安全: 生成 PS(OceanWaterPixelStage)がスロット magic
		//      不一致で診断マゼンタを返す(bindless の誤参照へ踏み込まない)。海(OceanFeature)側は
		//      この binding の forwardPipeline / paramOffset を SyncOcean 経由で流用する。
		if (material.IsWater())
		{
			// 水面: WaterForward(深度 + velocity MRT)の PSO だけを結線。cook 失敗 = 無効のまま(海側が組み込み
			// 既定水面へ倒す。通常メッシュに貼られた場合は Water リストで診断マゼンタ)。
			binding.water = true;
			binding.forwardPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::WaterForward, vertexShader);
			_bindings.emplace(guid, binding);
			_resources.EvictCpuBulk(materialId);
			return binding;
		}
		if (material.IsTranslucent())
		{
			binding.translucent = true;
			// 生成失敗/空は DefaultPipeline(TranslucentForward)= マゼンタ 50% で描画継続。
			// 鏡映バリアントは**ここで同時作成**する(DXIL は下の EvictCpuBulk で解放されるため遅延不可)。
			binding.forwardPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::TranslucentForward, vertexShader);
			binding.forwardMirroredPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ForwardPixelShader(), MaterialVertexPath::TranslucentForward, vertexShader,
				/*mirrored*/ true);
			if (!binding.forwardPipeline.IsValid())
			{
				binding.forwardPipeline = _shaders.DefaultPipeline(MaterialVertexPath::TranslucentForward);
				binding.forwardMirroredPipeline =
					_shaders.DefaultPipeline(MaterialVertexPath::TranslucentForward, /*mirrored*/ true);
			}
			_bindings.emplace(guid, binding);
			// PSO 化済み = DXIL の CPU コピーは不要(インスタンス数に比例した常駐を消す)。
			_resources.EvictCpuBulk(materialId);
			return binding;
		}

		// 生成シェーダを持つマテリアルは PSO を hash で共有解決。無し(既定/palette/v1)は DefaultPipeline。
		// 鏡映(det<0)インスタンス用の winding 反転バリアントも**同時作成**する(DXIL は下の
		// EvictCpuBulk で解放されるため、収集時の遅延生成は不可)。
		binding.pipeline = _shaders.GetOrCreate(
			material.SourceHash(), material.PixelShader(), MaterialVertexPath::Standard, vertexShader);
		binding.mirroredPipeline = _shaders.GetOrCreate(
			material.SourceHash(), material.PixelShader(), MaterialVertexPath::Standard, vertexShader,
			/*mirrored*/ true);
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
		else if (material.HasResolveShader())
		{
			binding.resolvePipeline = _shaders.GetOrCreate(
				material.SourceHash(), material.ResolveShader(), MaterialVertexPath::VisBufferResolve);
		}
		// シャドウ depth の per-material PSO。Masked = マスク評価 PS(+WPO なら生成 VS)、
		// Opaque+WPO = 生成 VS のみの depth-only(PS 空を GetOrCreate が許す)。どちらでもない場合は
		// 無効のまま(シャドウはパス側の共通 depth PSO=従来)。
		binding.masked = material.BlendMode() == MaterialBlendMode::Masked;
		if ((binding.masked && material.HasShadowPixelShader())
			|| (binding.usesVertexStage && !binding.masked))
		{
			// 生成失敗時は GetOrCreate が DefaultPipeline(ShadowDepth)=無効を返す = 不透明縮退。
			binding.shadowPipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowPixelShader(), MaterialVertexPath::ShadowDepth, vertexShader);
		}
		// ポイントライト距離マップ PSO(Masked または WPO。cook が同条件で距離 PS を焼いている)。
		if ((binding.masked || binding.usesVertexStage) && material.HasShadowDistancePixelShader())
		{
			binding.shadowDistancePipeline = _shaders.GetOrCreate(material.SourceHash(),
				material.ShadowDistancePixelShader(), MaterialVertexPath::ShadowDistance, vertexShader);
		}
		// Masked の VisBuffer マスクラスタ PSO(エンジン MS + cook 産マスク評価 PS のメッシュ PSO)。
		// 無効(旧 cook)なら MeshletPathSupported が false へ倒れレガシー描画のまま。
		if (binding.masked && material.HasVisBufferMaskPixelShader())
		{
			binding.visBufferMaskPipeline = _shaders.GetOrCreate(
				material.SourceHash(), material.VisBufferMaskPixelShader(), MaterialVertexPath::VisBufferMask);
		}
		// 既定マテリアル(生成 PS なし)のパラメータブロックは DefaultMaterialParams(=GpuMaterial 32B)
		// レイアウト。パストレーサのヒットシェーディングがフル PBR を読める(生成シェーダは近似のみ)。
		binding.rtDefaultMaterialLayout = !material.HasPixelShader();
		// レイトレースのヒットシェーディング用アルベド近似: 先頭のテクスチャ参照の解決済み SRV を採用する
		// (インポートのグラフはアルベドサンプルを最初に接続する慣習。生成マテリアルの完全評価は
		// レイでは実行できないため近似で持つ。参照なし/未解決は invalid=シェーダが定数色で描く)。
		{
			const Span<const MaterialProductTexture> textures{ material.Textures() };
			if (!textures.empty() && textures[0].offsetInBlock + sizeof(uint32_t) <= block.size())
			{
				std::memcpy(&binding.rtAlbedoTextureSrv, block.data() + textures[0].offsetInBlock, sizeof(uint32_t));
				// RT 経路(RayTracingScene)は**素の SRV index**を消費するので、アドレスモードの
				// パック bit を剥がす(未解決 0xFFFFFFFF はパックされていない = そのまま invalid)。
				if (binding.rtAlbedoTextureSrv != rhi::InvalidBindlessIndex)
				{
					binding.rtAlbedoTextureSrv &= 0x3FFFFFFFu;
				}
			}
		}
		// 登録は attach/編集時のみ(append-only)。GPU 反映は RenderPipeline がフレーム先頭で積む
		// MaterialSystem::Flush(追記分だけの CopyBuffer パス)が行う。容量拡張でバッファが再生成
		// されても、描画側(MeshFeature)は SRV を record 時に毎フレーム pull するので安全。
		_bindings.emplace(guid, binding);
		// PSO 化済み = DXIL の CPU コピーは不要(インスタンス数に比例した常駐を消す)。
		// パラメータブロック/表/sourceHash は残る(ResMaterial::EvictBulk はシェーダバイトのみ落とす)。
		_resources.EvictCpuBulk(materialId);
		return binding;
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

	bool MaterialBindingCache::Invalidate(const Guid& guid)
	{
		return _bindings.erase(guid) != 0;
	}
}
