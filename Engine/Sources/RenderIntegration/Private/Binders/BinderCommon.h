#pragma once
// エンジン標準 binder 群の共有面(Private)。公開契約は ZnRenderIntegration/ComponentRenderBinder.h。
#include <ZnRenderIntegration/ComponentRenderBinder.h>
#include <ZnRenderer/FoliageFeature.h> // FoliageScatterState(植生の 4 つの結線が共有するコマンドの宛先)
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
		// 読めているが、PSO の生成を待っている slot がある(§7-6 の段 3a。unresolved も立つ)。その slot には前の結線か既定が入っている。
		// 呼び手は、この間は描画物を作らない / 今の状態を保つ(既定のマテリアルで一瞬出るのを避ける)。揃うと Ready の通知で結び直される。
		bool pipelinesPending{ false };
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

	/**
	* 描画物を外すコマンドを積んで、ID を台帳へ返す(id は無効に戻す。無効なら何もしない)。remove = その種類の Feature の「外す」。
	* コマンドは積んだ順に適用されるので、同じ同期点の中で「状態を積む → 外す」と積んでも、描画物は残らない。
	*/
	template<RenderCommandName Name, class Feature, class IdT>
	void ReleaseRenderObject(const RenderBindContext& context, IdT& id, void (Feature::*remove)(IdT), TRenderObjectIdAllocator<IdT>& allocator)
	{
		if (!id.IsValid())
		{
			return;
		}
		context.commands.template Push<Name>(remove, id);
		allocator.Release(id);
		id = IdT{};
	}

	/**
	* 選択できる種類の描画物へ、選択の変更のコマンドを積む(無効な ID は何もしない)。select = その種類の Feature の「選択」。
	* **その描画物を作るコマンド(Set)より後に積むこと**(無い ID への選択は、適用側で何もしない)。
	*/
	template<RenderCommandName Name, class Feature, class IdT>
	void PushRenderObjectSelected(const RenderBindContext& context, const IdT id, const bool selected, void (Feature::*select)(IdT, bool))
	{
		if (id.IsValid())
		{
			context.commands.template Push<Name>(select, id, selected);
		}
	}

	//--- 植生の範囲(散布 / ペイント / 焼き込み配置 / 実行時生成の 4 つの結線が、同じ種類 = FoliageFeature の範囲へ積む)---

	/** 範囲の「今の状態」を積む(適用側は、形が同じなら定数だけ差し替え、違えば取り直す)。 */
	inline void PushFoliageScatter(const RenderBindContext& context, FoliageScatterState&& state)
	{
		context.commands.Push<u8"Foliage.SetScatter">(&FoliageFeature::SetScatter, std::move(state));
	}

	inline void PushFoliageScatterSelected(const RenderBindContext& context, const FoliageScatterObjectId id, const bool selected)
	{
		PushRenderObjectSelected<u8"Foliage.SetScatterSelected">(context, id, selected, &FoliageFeature::SetScatterSelected);
	}

	inline void ReleaseFoliageScatter(const RenderBindContext& context, FoliageScatterObjectId& id)
	{
		ReleaseRenderObject<u8"Foliage.RemoveScatter">(context, id, &FoliageFeature::RemoveScatter, context.objectIds.foliageScatters);
	}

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
