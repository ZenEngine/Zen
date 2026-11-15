#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/TerrainErosionBake.h>
#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/VolumetricCloudsFeature.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/EditorIconFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/AssertionMacros.h>      // Get<T> の未登録 check
#include <ZnCore/Reflection/TypeInfo.h>  // HashReflectedName(feature 型キー)
#include <ZnRenderCore/SamplerCache.h>
#include <ZnRenderCore/DebugDraw.h>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	class IRenderFeature;
	class MaterialSystem;
	class MaterialCollectionBuffer;
	class MaterialShaderCache;
	class GiProbeVolume;
	class MeshletScene;
	class SubsurfaceProfileBuffer;
	class HairFeature;
	struct RenderSceneUpdate;       // ZnRenderer/RenderSceneUpdate.h
	struct RenderSceneUpdateResult;
	class RenderSystem;
	class RenderMeshSystem;

	/**
	* 描画対象のシーン = **render features の所有者**(O3DE の RPI::Scene が FeatureProcessor を所有するのと同型)。
	* 組み込み feature(mesh / point light / directional light)はここが生成・所有し、World との結線
	* (RenderSceneBinder)や描画(RenderViewport)は scene 経由で feature に触る。ループ(EngineLoop)は
	* scene を1つ持つだけで、個々の feature を知らない。
	* 当面は所有+列挙のみ。将来はエンティティ/ECS や可視性カリングへ拡張する。
	*/
	class ZNRENDERER_API RenderScene final
	{
	public:
		/** 組み込み features を生成し、グローバルサービス(シェーダ/共有マテリアルバッファ)と結線する(device は system が所有)。 */
		explicit RenderScene(RenderSystem& system);
		~RenderScene();

		RenderScene(const RenderScene&) = delete;
		RenderScene& operator=(const RenderScene&) = delete;

		[[nodiscard]] MeshFeature& GetMeshFeature() noexcept { return *_meshFeature; }
		[[nodiscard]] const MeshFeature& GetMeshFeature() const noexcept { return *_meshFeature; }
		// const 側も非 const 参照を返す(描画パス=const RenderScene 経由で dispatch を積むため。
		// GetMeshletScene と同じ理由)。
		[[nodiscard]] SkinningFeature& GetSkinningFeature() const noexcept { return *_skinning; }
		/** 地形 feature(ノード=通常の meshlet インスタンス+GPU 生成頂点)。Skinning と同じく const 経由で操作可。 */
		[[nodiscard]] TerrainFeature& GetTerrainFeature() const noexcept { return *_terrain; }
		/** 地形の編集セッション(エディタのブラシ。ProceduralLandscape.md L1-b)。scene 寿命・const 経由で操作可。 */
		[[nodiscard]] TerrainEditSession& GetTerrainEditSession() const noexcept { return *_terrainEdit; }
		/** 地形の侵食ベイク(エディタ「Bake」。ProceduralLandscape.md L7)。scene 寿命・const 経由で操作可。 */
		[[nodiscard]] TerrainErosionBake& GetTerrainErosionBake() const noexcept { return *_terrainErosion; }
		/** FFT 海洋 feature(Terrain と同型。const 経由で操作可)。 */
		[[nodiscard]] OceanFeature& GetOceanFeature() const noexcept { return *_ocean; }
		/** 川の水面 feature(スプラインの帯メッシュ + 海と同じ水パス。River.md)。 */
		[[nodiscard]] RiverFeature& GetRiverFeature() const noexcept { return *_river; }
		/** スプライン沿いの帯メッシュ(道路メッシュ。ProceduralLandscape.md §13.14)。 */
		[[nodiscard]] SplineMeshFeature& GetSplineMeshFeature() const noexcept { return *_splineMesh; }
		/** 植生散布(GPU 生成。MeshletScene のスロット範囲へ毎フレーム直書き。Foliage.md M7)。 */
		[[nodiscard]] FoliageFeature& GetFoliageFeature() const noexcept { return *_foliage; }
		[[nodiscard]] PointLightFeature& GetPointLightFeature() noexcept { return *_pointLights; }
		[[nodiscard]] const PointLightFeature& GetPointLightFeature() const noexcept { return *_pointLights; }
		[[nodiscard]] SpotLightFeature& GetSpotLightFeature() noexcept { return *_spotLights; }
		[[nodiscard]] const SpotLightFeature& GetSpotLightFeature() const noexcept { return *_spotLights; }
		[[nodiscard]] DirectionalLightFeature& GetDirectionalLightFeature() noexcept { return *_directionalLights; }
		[[nodiscard]] const DirectionalLightFeature& GetDirectionalLightFeature() const noexcept { return *_directionalLights; }
		[[nodiscard]] SkyAtmosphereFeature& GetSkyAtmosphereFeature() noexcept { return *_skyAtmosphere; }
		[[nodiscard]] const SkyAtmosphereFeature& GetSkyAtmosphereFeature() const noexcept { return *_skyAtmosphere; }
		/** ボリューメトリック雲(単一レコード。VolumetricCloudComponent → 結線層が Set/Clear)。 */
		[[nodiscard]] VolumetricCloudsFeature& GetVolumetricCloudsFeature() noexcept { return *_volumetricClouds; }
		[[nodiscard]] const VolumetricCloudsFeature& GetVolumetricCloudsFeature() const noexcept { return *_volumetricClouds; }
		/** Volumetric Fog(大域 1 レコード + 局所ボリューム。VolumetricFogComponent/FogVolumeComponent → 結線層)。 */
		[[nodiscard]] VolumetricFogFeature& GetVolumetricFogFeature() noexcept { return *_volumetricFog; }
		[[nodiscard]] const VolumetricFogFeature& GetVolumetricFogFeature() const noexcept { return *_volumetricFog; }
		[[nodiscard]] PostProcessVolumeFeature& GetPostProcessVolumeFeature() noexcept { return *_postProcessVolumes; }
		[[nodiscard]] const PostProcessVolumeFeature& GetPostProcessVolumeFeature() const noexcept { return *_postProcessVolumes; }
		/** スカイライト(IBL)feature。MaterialSystem と同じく非所有参照の口(const scene 経由でも操作可)。 */
		[[nodiscard]] SkyLightFeature& GetSkyLightFeature() const noexcept { return *_skyLight; }

		/** ReflectionProbe(ローカル反射)feature。SkyLight と同じく非所有参照の口。 */
		[[nodiscard]] ReflectionProbeFeature& GetReflectionProbeFeature() const noexcept { return *_reflectionProbe; }

		/** デカール feature(G-Buffer デカール)。SkyLight と同じく非所有参照の口。 */
		[[nodiscard]] DecalFeature& GetDecalFeature() const noexcept { return *_decals; }
		[[nodiscard]] EffectFeature& GetEffectFeature() const noexcept { return *_effects; }

		/** エディタ開発アイコン feature(メッシュを持たないコンポーネントの選択可能ビルボード)。 */
		[[nodiscard]] EditorIconFeature& GetEditorIconFeature() const noexcept { return *_editorIcons; }

		/** シーンのレイトレース表現(BLAS/TLAS + シェーディングテーブル)。非対応デバイスは Update が no-op。 */
		[[nodiscard]] RayTracingScene& GetRayTracingScene() const noexcept { return *_rayTracing; }

		/**
		* 適応プローブボリューム GI(gi.bakevolume)。**焼いた結果はレベルのデータ**なので view ではなく
		* scene が持つ = 同じシーンを描く全 view が 1 つのボリュームを共有し、パイプラインを作り直しても残る。
		* 駆動(要求の取り込み/フレームデータ公開/ベイクの積み込み)は RayTracingNode::PrepareScene が
		* エンジンフレーム 1 回で行う。
		*/
		[[nodiscard]] GiProbeVolume& GetGiProbeVolume() const noexcept { return *_giProbeVolume; }

		/**
		* メッシュレット GPU シーン(VisBuffer 経路のインスタンス/スロットバッファ)。MeshFeature の保持
		* インスタンスから毎フレーム再構築する**シーン寿命**のデータ(パイプラインは view 共有のため持たない)。
		*/
		[[nodiscard]] MeshletScene& GetMeshletScene() const noexcept { return *_meshletScene; }

		/**
		* サブサーフェスのプロファイルの表と GPU バッファ(シーンごと。Docs/Design/SubsurfaceScattering.md §8.1)。
		* 結線層が枠を Acquire / Release し、CollectNode::PrepareScene が枠 0(既定)を置いて GPU へ転送する。
		*/
		[[nodiscard]] SubsurfaceProfileBuffer& GetSubsurfaceProfiles() const noexcept { return *_subsurfaceProfiles; }

		/** ストランドの髪(グルームの GPU 資源とインスタンス。Docs/Design/StrandHair.md §3)。描画は Hair ノード。 */
		[[nodiscard]] HairFeature& GetHairFeature() const noexcept { return *_hair; }

		/** 共有マテリアルバッファ(RenderSystem 所有・非所有参照)。結線層が scene 経由で内部解決するための口。 */
		[[nodiscard]] MaterialSystem& GetMaterialSystem() const noexcept { return _materials; }
		/** メッシュ GPU 実体の所有者(RenderSystem 所有・全シーン共有)。診断(VisBuffer のダンプ)が実体から資産の Guid を逆引きする口。 */
		[[nodiscard]] RenderMeshSystem& GetRenderMeshSystem() const noexcept;
		/** Material Parameter Collection の値バッファ(RenderSystem 所有・全シーン共有)。結線層が参照を焼き込む/値を書く口。 */
		[[nodiscard]] MaterialCollectionBuffer& GetMaterialCollectionBuffer() const noexcept { return _materialCollections; }

		/**
		* ボリューメトリック雲をこのシーンで描くか(既定 true。global CVar r.VolumetricClouds、
		* VolumetricCloudsFeature::IsActive() との AND)。アセットプレビュー等の軽量シーンが雲をオプトアウトする口。
		*/
		void SetVolumetricCloudsEnabled(const bool enabled) noexcept { _volumetricCloudsEnabled = enabled; }
		[[nodiscard]] bool VolumetricCloudsEnabled() const noexcept { return _volumetricCloudsEnabled; }

		/**
		* コンソールのベイク要求(gi.bakevolume)をこのシーンが受けるか(既定 true)。
		* プレビュー/サムネイルのシーンは false = アセットを見るための軽量シーンなので、レベルに向けた
		* ベイクを横取りしない(要求は世代カウンタなのでシーンごとに独立に取り込まれる)。
		*/
		void SetGiProbeBakeEnabled(const bool enabled) noexcept { _giProbeBakeEnabled = enabled; }
		[[nodiscard]] bool GiProbeBakeEnabled() const noexcept { return _giProbeBakeEnabled; }

		/**
		* 場面の風(植生の揺れ。Docs/Design/Foliage.md M4)。書き手は結線層(WindComponent の binder。同期点の中)。
		* 既定値 = 風の部品が無い場面の風(以前のグローバル CVar r.Foliage.Wind.* の既定と同じ値)。
		*/
		struct WindSettings final
		{
			float direction[3]{ 1.0f, 0.0f, 0.0f }; // 水平面の単位ベクトル(世界空間)
			float strength{ 1.0f };                 // 揺れの振幅の倍率(0 = 無風)
			float speed{ 1.0f };                    // 揺れの周波数の倍率
			float gust{ 0.5f };                     // 脈動の深さ(0..1)
		};
		void SetWindSettings(const WindSettings& settings) noexcept { _wind = settings; }
		[[nodiscard]] const WindSettings& GetWindSettings() const noexcept { return _wind; }

		/** マテリアルシェーダの PSO キャッシュ(RenderSystem 所有・非所有参照)。結線層が PSO を解決する口。 */
		[[nodiscard]] MaterialShaderCache& GetMaterialShaderCache() const noexcept { return _materialShaders; }

		/** 動的サンプラの共有キャッシュ(RenderSystem 所有・非所有参照)。結線層がテクスチャ参照へ詰めるサンプラ index を解決する口。 */
		[[nodiscard]] SamplerCache& GetSamplerCache() const noexcept { return _samplers; }

		/** 組み込み以外の feature を追加登録する(非所有・拡張用)。 */
		void AddFeature(IRenderFeature* feature);

		/**
		* このフレームで最初にこのシーンを描くパイプラインだけ true(RenderPipeline が PrepareScene を 1 回に絞る口)。
		* 複数 view(4 分割/プレビュー/プローブ)が同じ scene を描いても、view 非依存の feature 更新は 1 回で済む。
		*/
		[[nodiscard]] bool TryBeginFramePrepare(const uint64_t frameIndex) const noexcept
		{
			if (_preparedFrame == frameIndex + 1)
			{
				return false;
			}
			_preparedFrame = frameIndex + 1; // 0 = 未準備(frameIndex 0 と区別するため +1)
			return true;
		}

		/**
		* 描画フレームの末尾(RenderSystem::EndRenderFrame が生存する全 scene へ配る。描画側専用)。
		* prevTransform を「描いた transform」へ追従させる。ゲーム側(結線層)は呼ばない。
		*/
		void EndRenderFrame();

		/**
		* RenderSceneUpdate(結線層が同期点で作る所有 packet)を適用する(§7-4 / §7-6)。宛先の世代と連番を確かめてから、
		* 種類ごとの節を、その種類の Feature へ宣言順に渡す(各 Feature が RenderObjectId → 内部ハンドルの表を持つ)。
		* 結線層は Feature を直接呼ばず、packet を作ってここへ渡す。今は同期点の直後に同じスレッドで呼ばれる。
		* sim と描画を重ねる段では描画フレームの先頭で呼ぶ。
		*/
		[[nodiscard]] RenderSceneUpdateResult ApplyUpdate(const RenderSceneUpdate& update);
		/** 最後に適用した packet の連番(テスト・診断用)。 */
		[[nodiscard]] uint64_t LastAppliedUpdateSequence() const noexcept { return _lastUpdateSequence; }
		/** packet 経路で作られて生きている描画物の数(全種類の合計。テスト・診断用)。 */
		[[nodiscard]] size_t UpdateObjectCount() const noexcept;

		/** この scene の世代(プロセス内で一意・生成ごとに増える)。packet の宛先照合に使う。 */
		[[nodiscard]] uint64_t Epoch() const noexcept { return _epoch; }

		/**
		* このシーンのデバッグ線のキュー。生産者は World 経由(Engine の DebugDraw::Line(World&, …))かプレビューの持ち主。
		* 描くのはこのシーンを描くビューの DebugDrawPass だけ(他のシーンのビューへは出ない)。公開は RenderSystem::PublishDebugDraw。
		*/
		[[nodiscard]] DebugDrawQueue& DebugLines() noexcept { return _debugLines; }
		[[nodiscard]] const DebugDrawQueue& DebugLines() const noexcept { return _debugLines; }

		/** DrawPacket を提出する feature 群(RenderViewport が毎フレーム回す)。 */
		[[nodiscard]] const std::vector<IRenderFeature*>& Features() const noexcept { return _features; }

		//--- 型キー引き(拡張 feature の窓口。組み込みは上の typed getter と同じ実体を返す)---
		//
		// 型キーは feature クラスが宣言する `static constexpr const char8_t* kFeatureName`(名前ハッシュ)。
		// 実行時型情報も DLL 境界をまたぐ static アドレスも使わない(Debug=DLL 構成でキーが割れない)。
		// 結線層(RenderIntegration)の binder や外部モジュールは、RenderScene のヘッダを編集せずに
		// 自分の feature をここへ登録して引ける(所有は scene = 組み込みと同じ寿命)。

		/** 登録済み feature を型で引く(未登録は null)。 */
		template<class T>
		[[nodiscard]] T* Find() const noexcept
		{
			return static_cast<T*>(FindFeatureByKey(FeatureKey<T>()));
		}

		/** 登録済み feature を型で引く(未登録は check 失敗)。 */
		template<class T>
		[[nodiscard]] T& Get() const
		{
			T* feature{ Find<T>() };
			ZEN_CHECK(feature != nullptr);
			return *feature;
		}

		/**
		* 拡張 feature を所有付きで登録する(同一型の二重登録は check 失敗)。IRenderFeature 派生なら
		* DrawPacket 提出の列挙にも載せる(組み込みの後=描画順は登録順)。返値は登録した実体。
		*/
		template<class T>
		T& AddOwnedFeature(std::unique_ptr<T> feature)
		{
			T& ref{ *feature };
			RegisterOwnedFeature(FeatureKey<T>(), std::move(feature), AsRenderFeature(&ref));
			return ref;
		}

		/** feature 型の登録キー(名前ハッシュ。宣言は各 feature の kFeatureName)。 */
		template<class T>
		[[nodiscard]] static constexpr uint32_t FeatureKey() noexcept
		{
			return HashReflectedName(T::kFeatureName);
		}

	private:
		/** 型消去した所有 feature(拡張用)。 */
		struct OwnedFeature final
		{
			std::unique_ptr<void, void (*)(void*)> instance;
		};

		template<class T>
		[[nodiscard]] static IRenderFeature* AsRenderFeature(T* feature) noexcept
		{
			if constexpr (std::is_base_of_v<IRenderFeature, T>)
			{
				return feature;
			}
			else
			{
				return nullptr;
			}
		}

		void RegisterFeature(uint32_t key, void* feature);
		void RegisterOwnedFeature(uint32_t key, std::unique_ptr<void, void (*)(void*)> feature, IRenderFeature* drawFeature);
		[[nodiscard]] void* FindFeatureByKey(uint32_t key) const noexcept;

		template<class T>
		void RegisterOwnedFeature(const uint32_t key, std::unique_ptr<T> feature, IRenderFeature* drawFeature)
		{
			RegisterOwnedFeature(key,
				std::unique_ptr<void, void (*)(void*)>{ feature.release(), [](void* p) { delete static_cast<T*>(p); } },
				drawFeature);
		}

		DebugDrawQueue _debugLines{};
		bool _volumetricCloudsEnabled{ true };
		bool _giProbeBakeEnabled{ true }; // gi.bakevolume の対象(プレビュー系シーンは false)
		WindSettings _wind{};
		mutable uint64_t _preparedFrame{ 0 }; // TryBeginFramePrepare(最後に PrepareScene したフレーム+1)
		std::unique_ptr<MeshFeature> _meshFeature;
		std::unique_ptr<SkinningFeature> _skinning; // コンピュートスキニング(pre-skinning cache)
		std::unique_ptr<TerrainFeature> _terrain;   // 地形(quadtree LOD + 頂点生成 CS。MeshFeature へインスタンスを積む)
		std::unique_ptr<TerrainEditSession> _terrainEdit; // 地形編集セッション(ブラシ。_terrain より後に生成・先に破棄)
		std::unique_ptr<TerrainErosionBake> _terrainErosion; // 侵食ベイク(オフライン compute。L7)
		std::unique_ptr<OceanFeature> _ocean;       // FFT 海洋(同型)
		std::unique_ptr<RiverFeature> _river;       // 川の水面(帯メッシュ。海と同じ水パス)
		std::unique_ptr<SplineMeshFeature> _splineMesh; // スプライン沿いの帯メッシュ(道路)
		std::unique_ptr<FoliageFeature> _foliage;   // 植生散布(GPU 生成 → MeshletScene 範囲直書き)
		std::unique_ptr<PointLightFeature> _pointLights;
		std::unique_ptr<SpotLightFeature> _spotLights;
		std::unique_ptr<DirectionalLightFeature> _directionalLights;
		std::unique_ptr<SkyAtmosphereFeature> _skyAtmosphere;
		std::unique_ptr<VolumetricCloudsFeature> _volumetricClouds; // 雲パラメータ(単一レコード)
		std::unique_ptr<VolumetricFogFeature> _volumetricFog;       // フォグ(大域 + 局所ボリューム)
		std::unique_ptr<PostProcessVolumeFeature> _postProcessVolumes; // ポストプロセスの Volume / カメラ / Effect レコード(CPU のみ)
		std::unique_ptr<SkyLightFeature> _skyLight;
		std::unique_ptr<ReflectionProbeFeature> _reflectionProbe;
		std::unique_ptr<DecalFeature> _decals;
		std::unique_ptr<EffectFeature> _effects;
		std::unique_ptr<EditorIconFeature> _editorIcons; // エディタ開発アイコン(ビルボード)
		std::unique_ptr<RayTracingScene> _rayTracing;
		std::unique_ptr<GiProbeVolume> _giProbeVolume; // 適応プローブボリューム GI(ベイク結果 = シーンのデータ)
		std::unique_ptr<MeshletScene> _meshletScene;
		std::unique_ptr<SubsurfaceProfileBuffer> _subsurfaceProfiles; // 肌のプロファイルの表(枠 0 = 既定)
		std::unique_ptr<HairFeature> _hair; // ストランドの髪(DrawPacket は出さない。Hair ノードが引く)
		uint64_t _lastUpdateSequence{ 0 }; // ApplyUpdate が最後に適用した連番
		uint64_t _epoch{ 0 };
		std::vector<IRenderFeature*> _features{}; // 非所有ビュー(組み込み mesh + 外部追加)
		std::unordered_map<uint32_t, void*> _featureByKey{}; // 型キー → feature(組み込み+拡張。非所有ビュー)
		std::vector<OwnedFeature> _ownedFeatures{};          // 拡張 feature の所有(登録順に破棄=逆順)
		RenderSystem& _system;                    // 非所有(登録/解除の相手。scene より長寿)
		MaterialSystem& _materials;              // 非所有(RenderSystem が所有)
		MaterialCollectionBuffer& _materialCollections; // 非所有(RenderSystem が所有・全シーン共有)
		MaterialShaderCache& _materialShaders;    // 非所有(RenderSystem が所有)
		SamplerCache& _samplers;                  // 非所有(RenderSystem が所有)
	};
}
