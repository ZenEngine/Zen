#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <string>

namespace zen
{
	/**
	* C# スクリプトの**データアンカー**(振る舞いは持たない)。「このエンティティに managed スクリプト
	* `_scriptType` が付いている」という事実だけをエンティティ側に錨として保持し、インスタンスの生成・
	* Update・破棄は managed 側(ZenManaged の ScriptHost)が行う。結線は ScriptComponentSink
	* (World 添付)経由で、SceneSync の AttachComponent が未知型名をスクリプト型として routing する。
	* cooked(Prefab/Level)からは PrefabInstantiator が同じ結線で復元する(record = 本型名 + スクリプト型名 + blob)。
	* プロパティの真実は wire の ZTFS v2 blob(managed が適用)であり、本コンポーネントは反映しない。
	* 型の同一性は完全修飾型名(C++ コンポーネントと同じ規則。リネームは wire 破壊 = 再 cook)。
	*/
	ZNCLASS(AddComponentMenu = "Gameplay/Script")
	class ZNENGINE_API ScriptComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const std::u8string& GetScriptType() const noexcept { return _scriptType; }
		void SetScriptType(std::u8string scriptType) { _scriptType = std::move(scriptType); }

		/**
		* スクリプトの hard 参照(`[ZnProperty] ResCurveFloat Curve;` のような無印マーカー型のフィールド)のピン。
		* managed が値を適用するたびに参照の一覧を渡し、ScriptHost が `ResourceManager::Load` の要求ハンドルで差し替える
		* (自動ロード + ピン = C++ の TResourcePtr フィールドと同じ意味論)。アンカーの破棄(detach / Entity 破棄 /
		* PIE 世界の破棄)で自然に外れる。反映しない・保存しない(値の真実は managed の blob)。
		*/
		void SetHardResourcePins(ResourceLoadRequestPtr pins) noexcept { _hardPins = std::move(pins); }
		[[nodiscard]] const ResourceLoadRequestPtr& GetHardResourcePins() const noexcept { return _hardPins; }

	private:
		std::u8string _scriptType{}; // managed 型の完全名(例 "Game.EnemyAI")。identity は型名文字列
		ResourceLoadRequestPtr _hardPins{}; // hard 参照のピン(非反映)
	};
}
