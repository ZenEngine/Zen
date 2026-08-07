#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/EditorIconFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <vector>

namespace zen
{
	class IRenderFeature;
	class MaterialSystem;
	class MaterialShaderCache;
	class MeshletScene;
	class RenderSystem;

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
		[[nodiscard]] PointLightFeature& GetPointLightFeature() noexcept { return *_pointLights; }
		[[nodiscard]] const PointLightFeature& GetPointLightFeature() const noexcept { return *_pointLights; }
		[[nodiscard]] SpotLightFeature& GetSpotLightFeature() noexcept { return *_spotLights; }
		[[nodiscard]] const SpotLightFeature& GetSpotLightFeature() const noexcept { return *_spotLights; }
		[[nodiscard]] DirectionalLightFeature& GetDirectionalLightFeature() noexcept { return *_directionalLights; }
		[[nodiscard]] const DirectionalLightFeature& GetDirectionalLightFeature() const noexcept { return *_directionalLights; }
		[[nodiscard]] SkyAtmosphereFeature& GetSkyAtmosphereFeature() noexcept { return *_skyAtmosphere; }
		[[nodiscard]] const SkyAtmosphereFeature& GetSkyAtmosphereFeature() const noexcept { return *_skyAtmosphere; }
		/** スカイライト(IBL)feature。MaterialSystem と同じく非所有参照の口(const scene 経由でも操作可)。 */
		[[nodiscard]] SkyLightFeature& GetSkyLightFeature() const noexcept { return *_skyLight; }

		/** ReflectionProbe(ローカル反射)feature。SkyLight と同じく非所有参照の口。 */
		[[nodiscard]] ReflectionProbeFeature& GetReflectionProbeFeature() const noexcept { return *_reflectionProbe; }

		/** デカール feature(G-Buffer デカール)。SkyLight と同じく非所有参照の口。 */
		[[nodiscard]] DecalFeature& GetDecalFeature() const noexcept { return *_decals; }

		/** エディタ開発アイコン feature(メッシュを持たないコンポーネントの選択可能ビルボード)。 */
		[[nodiscard]] EditorIconFeature& GetEditorIconFeature() const noexcept { return *_editorIcons; }

		/** シーンのレイトレース表現(BLAS/TLAS + シェーディングテーブル)。非対応デバイスは Update が no-op。 */
		[[nodiscard]] RayTracingScene& GetRayTracingScene() const noexcept { return *_rayTracing; }

		/**
		* メッシュレット GPU シーン(VisBuffer 経路のインスタンス/スロットバッファ)。MeshFeature の保持
		* インスタンスから毎フレーム再構築する**シーン寿命**のデータ(パイプラインは view 共有のため持たない)。
		*/
		[[nodiscard]] MeshletScene& GetMeshletScene() const noexcept { return *_meshletScene; }

		/** 共有マテリアルバッファ(RenderSystem 所有・非所有参照)。結線層が scene 経由で内部解決するための口。 */
		[[nodiscard]] MaterialSystem& GetMaterialSystem() const noexcept { return _materials; }

		/**
		* ボリューメトリック雲をこのシーンで描くか(既定 true。global CVar r.VolumetricClouds との AND)。
		* アセットプレビュー等の軽量シーンが雲をオプトアウトする口。
		*/
		void SetVolumetricCloudsEnabled(const bool enabled) noexcept { _volumetricCloudsEnabled = enabled; }
		[[nodiscard]] bool VolumetricCloudsEnabled() const noexcept { return _volumetricCloudsEnabled; }

		/** マテリアルシェーダの PSO キャッシュ(RenderSystem 所有・非所有参照)。結線層が PSO を解決する口。 */
		[[nodiscard]] MaterialShaderCache& GetMaterialShaderCache() const noexcept { return _materialShaders; }

		/** 組み込み以外の feature を追加登録する(非所有・拡張用)。 */
		void AddFeature(IRenderFeature* feature);

		/** DrawPacket を提出する feature 群(RenderViewport が毎フレーム回す)。 */
		[[nodiscard]] const std::vector<IRenderFeature*>& Features() const noexcept { return _features; }

	private:
		bool _volumetricCloudsEnabled{ true };
		std::unique_ptr<MeshFeature> _meshFeature;
		std::unique_ptr<SkinningFeature> _skinning; // コンピュートスキニング(pre-skinning cache)
		std::unique_ptr<PointLightFeature> _pointLights;
		std::unique_ptr<SpotLightFeature> _spotLights;
		std::unique_ptr<DirectionalLightFeature> _directionalLights;
		std::unique_ptr<SkyAtmosphereFeature> _skyAtmosphere;
		std::unique_ptr<SkyLightFeature> _skyLight;
		std::unique_ptr<ReflectionProbeFeature> _reflectionProbe;
		std::unique_ptr<DecalFeature> _decals;
		std::unique_ptr<EditorIconFeature> _editorIcons; // エディタ開発アイコン(ビルボード)
		std::unique_ptr<RayTracingScene> _rayTracing;
		std::unique_ptr<MeshletScene> _meshletScene;
		std::vector<IRenderFeature*> _features{}; // 非所有ビュー(組み込み mesh + 外部追加)
		MaterialSystem& _materials;               // 非所有(RenderSystem が所有)
		MaterialShaderCache& _materialShaders;    // 非所有(RenderSystem が所有)
	};
}
