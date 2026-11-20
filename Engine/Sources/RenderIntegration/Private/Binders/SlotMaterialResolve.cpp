#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceManager.h>

namespace zen
{
	SlotMaterialResolution ResolveSlotMaterials(const RenderBindContext& context, const uint32_t slotCount,
		TArray<TResourcePtr<ResMaterial>>& overrides, const std::vector<ResourceId>& defaults)
	{
		SlotMaterialResolution result{};
		result.slots.assign(slotCount, context.bridge.FallbackMaterial());
		const uint32_t overrideCount{ static_cast<uint32_t>(overrides.Num()) };
		for (uint32_t slot{ 0 }; slot < slotCount; ++slot)
		{
			if (slot < overrideCount && overrides[slot].GetResourceId().IsValid())
			{
				const ResourceId overrideId{ overrides[slot].GetResourceId() };
				result.materialIds.push_back(overrideId.value);
				TResourcePtr<ResMaterial> fresh{ context.resources.TryGet<ResMaterial>(overrideId) };
				if (!fresh)
				{
					result.unresolved = true; // Ready 通知(OnResourceReady)の再同期で完成
					continue;
				}
				// staleness 規則: 常に正本を引き、差し替わっていれば書き戻す(reload 追従)。
				if (fresh.Get() != overrides[slot].Get())
				{
					const bool firstResolve{ !overrides[slot].IsValid() };
					overrides[slot] = fresh;
					// エンティティ × スロットごとに 1 行なので Debug(F-018)。
					ZEN_LOG(LogRenderSceneBinder, Debug,
						u8"Material を{Action}しました: slot={Slot}/{SlotCount} guid={Guid}",
						firstResolve ? u8"解決" : u8"差し替え(reload)",
						slot, slotCount, fresh.GetResourceId().ToString().GetData());
				}
				// PSO がまだ無ければ待つ(未解決。揃うと Ready と同じ通知で結び直される)。返るのは前の結線か既定。
				bool pending{ false };
				result.slots[slot] = context.bridge.FindOrRequestMaterial(*fresh, pending);
				result.unresolved = result.unresolved || pending;
				result.pipelinesPending = result.pipelinesPending || pending;
				continue;
			}

			// 上書きなし: メッシュ既定。参照先のロードはヘッダ Hard import の fan-out が行う
			// (未着の間この slot は fallback。Ready 通知の再同期で完成する)。
			if (slot < defaults.size() && defaults[slot].IsValid())
			{
				result.materialIds.push_back(defaults[slot].value);
				TResourcePtr<ResMaterial> material{ context.resources.TryGet<ResMaterial>(defaults[slot]) };
				if (material)
				{
					// Debug: この分岐は毎 Sync(transform 移動含む)で通る=Info だとロード時にログ洪水になる。
					ZEN_LOG(LogRenderSceneBinder, Debug,
						u8"Material を解決しました(メッシュ既定): slot={Slot}/{SlotCount} guid={Guid}",
						slot, slotCount, defaults[slot].value.ToString().GetData());
					bool pending{ false };
					result.slots[slot] = context.bridge.FindOrRequestMaterial(*material, pending);
					result.unresolved = result.unresolved || pending;
				result.pipelinesPending = result.pipelinesPending || pending;
				}
				else
				{
					// メッシュ既定 material はメッシュ product の Hard import=ロードは fan-out 済み。
					// ここで要求を重ねない(ImportMap 欠落の cook バグを隠さない)。
					ZEN_LOG(LogRenderSceneBinder, Debug,
						u8"メッシュ既定 Material 未 Ready: slot={Slot} guid={Guid}",
						slot, defaults[slot].value.ToString().GetData());
					result.unresolved = true;
				}
			}
		}
		return result;
	}
}
