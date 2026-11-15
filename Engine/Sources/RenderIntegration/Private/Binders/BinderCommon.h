#pragma once
// エンジン標準 binder 群の共有面(Private)。公開契約は ZnRenderIntegration/ComponentRenderBinder.h。
#include <ZnRenderIntegration/ComponentRenderBinder.h>
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h> // TResourcePtr
#include <ZnEngine/Assets/ResMaterial.h> // TResourcePtr<ResMaterial> の制約(完全型)
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	// 結線層共通のログカテゴリ(定義は RenderSceneBinder.cpp)。
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogRenderSceneBinder, Info, All);

	//--- エンジン標準 binder の生成関数(登録は RegisterEngineComponentRenderBinders)---
	std::unique_ptr<IComponentRenderBinder> CreateStaticMeshRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateSkinnedMeshRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateLightRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateSkyAtmosphereRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateSkyLightRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateWindRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateVolumetricCloudsRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateVolumetricFogRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateFogVolumeRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreatePostProcessVolumeRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreatePostProcessCameraRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreatePostProcessEffectRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateReflectionProbeRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateDecalRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateGroomRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateEffectRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateTerrainRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateOceanRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateRiverRenderBinder(const RenderBindContext& context); // 川の水面(River.md)
	std::unique_ptr<IComponentRenderBinder> CreateFoliageScatterRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateFoliagePaintedRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreatePlacedInstancesRenderBinder(const RenderBindContext& context);
	std::unique_ptr<IComponentRenderBinder> CreateBiomeRuntimeRenderBinder(const RenderBindContext& context);

	/**
	* メッシュの materialSlot 群の結線結果。slots[slot] = PSO+パラメータ(未達は fallback)。
	* materialIds = この結線が参照した material の Guid 群(上書き列+メッシュ既定列。アセット変化の影響判定用)。
	*/
	struct SlotMaterialResolution final
	{
		std::vector<MeshMaterialBinding> slots{};
		std::vector<Guid> materialIds{};
		bool unresolved{ false };
	};

	/**
	* per-slot のマテリアル解決(StaticMesh / SkinnedMesh 共通の規則):
	*   コンポーネント上書き(overrides[slot])→ メッシュ既定(defaults[slot])→ bridge の fallback。
	* TryGet は Hard 閉包(参照テクスチャ)込み Ready のみ返す。未達の slot は fallback のままにして
	* unresolved を立てる(部分状態で結線するとテクスチャ未解決 SRV が結線キャッシュへ焼き込まれるため)。
	* 上書き参照は staleness 規則(常に正本を引き、差し替わっていれば component へ書き戻す=reload 追従)。
	* ロード要求はここでは出さない(ルート要求は参照代入の境界=applier/spawn 側。閉包は ImportMap の fan-out)。
	*/
	[[nodiscard]] SlotMaterialResolution ResolveSlotMaterials(const RenderBindContext& context, uint32_t slotCount,
		TArray<TResourcePtr<ResMaterial>>& overrides, const std::vector<ResourceId>& defaults);

	/** Guid 群に id が含まれるか。 */
	[[nodiscard]] inline bool ContainsGuid(const std::vector<Guid>& ids, const Guid& id) noexcept
	{
		for (const Guid& candidate : ids)
		{
			if (candidate == id)
			{
				return true;
			}
		}
		return false;
	}
}
