#include <ZnRenderer/Pipeline/RenderPipelineRecipe.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipelineRegistry, Info, All);

	// ---- IRenderPipelineNode 既定実装 ----

	IRenderPipelineNode::~IRenderPipelineNode() = default;

	void* IRenderPipelineNode::QueryCapability(StringId) noexcept
	{
		return nullptr;
	}

	void IRenderPipelineNode::PrepareScene(RenderScenePrepareContext&)
	{
	}

	void IRenderPipelineNode::PrepareView(RenderFrame&)
	{
	}

	// ---- 登録簿(語彙)----

	RenderPipelineNodeRegistry& RenderPipelineNodeRegistry::Get() noexcept
	{
		static RenderPipelineNodeRegistry instance{};
		return instance;
	}

	bool RenderPipelineNodeRegistry::Register(const char8_t* id, const RenderPipelineNodeFactory factory,
		const RenderPipelineNodeDescribeFn describe)
	{
		const StringId key{ id };
		for (RenderPipelineNodeType& entry : _entries)
		{
			if (entry.id == key)
			{
				if (entry.sealed)
				{
					ZEN_LOG(LogRenderPipelineRegistry, Error,
						u8"[RenderPipeline] ノード '{Id}' は sealed(他の標準ノードが具象型で結合)なので差し替えできません。能力(Capability)経由の差し替えに変えるか、別 id で登録して Recipe で Replace する",
						id);
					return false;
				}
				++_generation;
				entry.factory = factory; // 同一 id は上書き(プラグインの差し替え)
				entry.describe = describe;
				return true;
			}
		}
		++_generation;
		_entries.push_back(RenderPipelineNodeType{ key, factory, describe, /*sealed=*/false });
		return true;
	}

	bool RenderPipelineNodeRegistry::RegisterIfAbsent(const char8_t* id, const RenderPipelineNodeFactory factory,
		const RenderPipelineNodeDescribeFn describe, const bool sealed)
	{
		const StringId key{ id };
		for (const RenderPipelineNodeType& entry : _entries)
		{
			if (entry.id == key)
			{
				return false;
			}
		}
		++_generation;
		_entries.push_back(RenderPipelineNodeType{ key, factory, describe, sealed });
		return true;
	}

	void RenderPipelineNodeRegistry::Unregister(const char8_t* id)
	{
		const StringId key{ id };
		if (std::erase_if(_entries, [key](const RenderPipelineNodeType& entry) { return entry.id == key && !entry.sealed; }) != 0)
		{
			++_generation;
		}
	}

	const RenderPipelineNodeType* RenderPipelineNodeRegistry::Find(const StringId id) const noexcept
	{
		for (const RenderPipelineNodeType& entry : _entries)
		{
			if (entry.id == id)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	bool RenderPipelineNodeRegistry::IsSealed(const StringId id) const noexcept
	{
		const RenderPipelineNodeType* const type{ Find(id) };
		return type != nullptr && type->sealed;
	}

	void RenderPipelineNodeRegistry::Clear()
	{
		_entries.clear();
		_customizers.clear();
		++_generation;
	}

	void RenderPipelineNodeRegistry::AddRecipeCustomizer(const char8_t* id, const RenderPipelineRecipeCustomizer customizer)
	{
		const StringId key{ id };
		++_generation;
		for (Customizer& entry : _customizers)
		{
			if (entry.id == key)
			{
				entry.fn = customizer;
				return;
			}
		}
		_customizers.push_back(Customizer{ key, customizer });
	}

	void RenderPipelineNodeRegistry::RemoveRecipeCustomizer(const char8_t* id)
	{
		const StringId key{ id };
		if (std::erase_if(_customizers, [key](const Customizer& entry) { return entry.id == key; }) != 0)
		{
			++_generation;
		}
	}

	void RenderPipelineNodeRegistry::ApplyRecipeCustomizers(RenderPipelineRecipe& recipe, const RenderPipelineDesc& settings) const
	{
		for (const Customizer& entry : _customizers)
		{
			if (entry.fn != nullptr)
			{
				entry.fn(recipe, settings);
			}
		}
	}

	// ---- ノード要求 ----

	const RenderPipelineNodeParam* RenderPipelineNodeRequest::FindParam(const StringId name) const noexcept
	{
		for (const RenderPipelineNodeParam& param : params)
		{
			if (param.name == name)
			{
				return &param;
			}
		}
		return nullptr;
	}

	float RenderPipelineNodeRequest::ParamOr(const StringId name, const float fallback) const noexcept
	{
		const RenderPipelineNodeParam* const param{ FindParam(name) };
		return param != nullptr ? param->value : fallback;
	}

	// ---- Recipe(構成)----

	RenderPipelineRecipe& RenderPipelineRecipe::Add(const char8_t* typeId)
	{
		return Add(typeId, typeId);
	}

	RenderPipelineRecipe& RenderPipelineRecipe::Add(const char8_t* typeId, const char8_t* instanceId)
	{
		return Add(RenderPipelineNodeRequest{ StringId{ instanceId }, StringId{ typeId } });
	}

	RenderPipelineRecipe& RenderPipelineRecipe::Add(RenderPipelineNodeRequest request)
	{
		if (!request.instanceId.IsValid())
		{
			request.instanceId = request.typeId;
		}
		if (!Contains(request.instanceId))
		{
			_nodes.push_back(std::move(request));
		}
		return *this;
	}

	RenderPipelineRecipe& RenderPipelineRecipe::Disable(const char8_t* instanceId)
	{
		const StringId key{ instanceId };
		std::erase_if(_nodes, [key](const RenderPipelineNodeRequest& request) { return request.instanceId == key; });
		return *this;
	}

	namespace
	{
		[[nodiscard]] std::u8string ToU8String(const char8_t* text)
		{
			return std::u8string{ text != nullptr ? text : u8"" };
		}
	}

	void RenderPipelineRecipe::ReportMissingAnchor(const char8_t* operation, const char8_t* anchorInstanceId, const char8_t* typeId)
	{
		// 黙って先頭/末尾へ落とす(旧挙動)と「挿したつもりのノードが別の位置で走る」を検出できない。
		// 記録して compile の検証エラーにする(Fail 方針なら開発時にその場で止まる)。
		_errors.push_back(ToU8String(operation) + u8"(" + ToU8String(anchorInstanceId) + u8", " + ToU8String(typeId)
			+ u8"): anchor '" + ToU8String(anchorInstanceId) + u8"' が Recipe にありません(Disable/改名済み? 公開 id は RenderPipeline.md §2-1-b)");
	}

	RenderPipelineRecipe& RenderPipelineRecipe::Replace(const char8_t* oldInstanceId, const char8_t* newTypeId)
	{
		const StringId oldKey{ oldInstanceId };
		const auto it{ std::find_if(_nodes.begin(), _nodes.end(),
			[oldKey](const RenderPipelineNodeRequest& request) { return request.instanceId == oldKey; }) };
		if (it == _nodes.end())
		{
			ReportMissingAnchor(u8"Replace", oldInstanceId, newTypeId);
			return *this;
		}
		it->typeId = StringId{ newTypeId };
		it->instanceId = it->typeId;
		it->params.clear();
		return *this;
	}

	RenderPipelineRecipe& RenderPipelineRecipe::InsertAfter(const char8_t* anchorInstanceId, const char8_t* typeId)
	{
		const StringId key{ typeId };
		if (Contains(key))
		{
			return *this;
		}
		const StringId anchor{ anchorInstanceId };
		const auto it{ std::find_if(_nodes.begin(), _nodes.end(),
			[anchor](const RenderPipelineNodeRequest& request) { return request.instanceId == anchor; }) };
		if (it == _nodes.end())
		{
			ReportMissingAnchor(u8"InsertAfter", anchorInstanceId, typeId);
			return *this;
		}
		_nodes.insert(it + 1, RenderPipelineNodeRequest{ key, key });
		return *this;
	}

	RenderPipelineRecipe& RenderPipelineRecipe::InsertBefore(const char8_t* anchorInstanceId, const char8_t* typeId)
	{
		const StringId key{ typeId };
		if (Contains(key))
		{
			return *this;
		}
		const StringId anchor{ anchorInstanceId };
		const auto it{ std::find_if(_nodes.begin(), _nodes.end(),
			[anchor](const RenderPipelineNodeRequest& request) { return request.instanceId == anchor; }) };
		if (it == _nodes.end())
		{
			ReportMissingAnchor(u8"InsertBefore", anchorInstanceId, typeId);
			return *this;
		}
		_nodes.insert(it, RenderPipelineNodeRequest{ key, key });
		return *this;
	}

	RenderPipelineRecipe& RenderPipelineRecipe::SetParam(const char8_t* instanceId, const char8_t* name, const float value)
	{
		const StringId key{ instanceId };
		const StringId paramName{ name };
		for (RenderPipelineNodeRequest& request : _nodes)
		{
			if (request.instanceId != key)
			{
				continue;
			}
			for (RenderPipelineNodeParam& param : request.params)
			{
				if (param.name == paramName)
				{
					param.value = value;
					return *this;
				}
			}
			request.params.push_back(RenderPipelineNodeParam{ paramName, value });
			return *this;
		}
		return *this;
	}

	bool RenderPipelineRecipe::Contains(const StringId instanceId) const noexcept
	{
		return Find(instanceId) != nullptr;
	}

	const RenderPipelineNodeRequest* RenderPipelineRecipe::Find(const StringId instanceId) const noexcept
	{
		for (const RenderPipelineNodeRequest& request : _nodes)
		{
			if (request.instanceId == instanceId)
			{
				return &request;
			}
		}
		return nullptr;
	}

	RenderPipelineRecipe DefaultRenderPipelineRecipe(const RenderPipelineDesc& settings)
	{
		// 標準 Deferred 構成。並びは既定順(実行順の真実は compile が依存宣言から導く)。
		RenderPipelineRecipe recipe{};
		for (const char8_t* id : {
			u8"Collect", u8"Wireframe", u8"GBuffer", u8"Decal", u8"Effect", u8"Shadow", u8"CloudShadow", u8"Environment",
			u8"Ssao", u8"Ssr", u8"Picking", u8"LightInputs", u8"RayTracing", u8"Reflections", u8"HairShadow", u8"Lighting", u8"Subsurface",
			u8"PathTracer", u8"Sky", u8"VolumetricFog", u8"Velocity", u8"Hair", u8"Water", u8"Translucent",
			u8"DebugSpheres", u8"Taa", u8"PostProcess", u8"Exposure", u8"LocalExposure", u8"Upscale", u8"DebugView", u8"Tonemap", u8"Fxaa",
			u8"SceneOverlay", u8"EditorHud" })
		{
			recipe.Add(id);
		}
		if (!settings.editorOverlays)
		{
			// ゲーム view: ピッキングとエディタ HUD(選択アウトライン/ギズモ/軸ナビ/統計)を積まない。
			// SceneOverlay は残る(グリッド/アイコンは settings を読んで持たず、デバッグ描画/履歴検証はゲームでも使う)。
			recipe.Disable(u8"Picking");
			recipe.Disable(u8"EditorHud");
		}
		if (!settings.enableSsr)
		{
			recipe.Disable(u8"Ssr"); // テンポラルが不向きな view。SSS は独立(旧構成の抱き合わせは廃止)
			recipe.Disable(u8"Reflections"); // 反射の層の新経路も同じ理由で積まない
		}
		if (!settings.enableLocalExposure)
		{
			recipe.Disable(u8"LocalExposure"); // アセットを見る view(プレビュー / サムネイル)。Volume が効いても明るさを局所的に変えない
		}
		// プラグインの介入(XeSS 等: Taa を外して自分のノードを挿す)。判断材料が変わったら NotifyRecipeInputsChanged で作り直される。
		RenderPipelineNodeRegistry::Get().ApplyRecipeCustomizers(recipe, settings);
		return recipe;
	}
}
