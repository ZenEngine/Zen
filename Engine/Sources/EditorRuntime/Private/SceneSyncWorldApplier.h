#pragma once
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace zen
{
	class Entity;
	class World;
	class ResourceManager;
	class RenderSceneBinder;

	/**
	* エディタ発シーン同期メッセージ(Scene*Msg。宣言 = EditorLinkMessages.h)を World へ適用する受信側。
	* デコード(ProductView)は呼び出し側(SceneSyncSubsystem の typeKey ディスパッチ)が行い、
	* ここは型付き op の適用のみ。EntityId はエディタ採番(越境キー)なので、native EntityId との
	* 対応を双方向 map で持つ。
	*
	* World を変更したら <see cref="RenderSceneBinder"/> へ push する(per-entity 同期)。これが描画側
	* (保持型 features)の唯一の更新起点(+dev 初期化)で、毎フレームの World 全走査は存在しない。
	*/
	class SceneSyncWorldApplier final
	{
	public:
		SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder& renderBinding);

		//--- 型付き op(SceneSyncSubsystem が typeKey で振り分けて呼ぶ)---
		void BeginLoad();
		void EndLoad();
		void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, bool visible = true);
		void Destroy(uint64_t id);
		void Rename(uint64_t id, std::string name);
		void Reparent(uint64_t id, uint64_t parent, int32_t index);
		/** 可視性(永続 Visible + 一時 EditorHidden)。階層合成と描画追従は World/binder が行う。 */
		void SetVisibility(uint64_t id, bool visible, bool editorHidden);
		void AttachComponent(uint64_t id, const std::string& typeName, Span<const std::byte> blob);
		void DetachComponent(uint64_t id, const std::string& typeName);
		/** Guid → cooked 絶対パス登録+ホットリロード再解決(binder 単一入口+プレビュー通知)。 */
		void RegisterAssetPath(const Guid& asset, std::u8string_view absolutePath);

		/** エディタ採番 id → native EntityId raw(未知は 0)。選択セット(SetSelection)の越境変換に使う。 */
		[[nodiscard]] uint64_t ToNativeRaw(uint64_t editorId) const;

		/** native EntityId raw → エディタ採番 id(未知は 0)。ピック結果(PickResult)の越境変換に使う。 */
		[[nodiscard]] uint64_t ToEditorId(uint64_t nativeRaw) const;

	private:
		// native reflection に無い型名の script 経路(ScriptComponent アンカー upsert + ScriptComponentSink 通知)。
		void TryAttachScriptComponent(EntityId nativeId, Entity& entity, const std::string& typeName, Span<const std::byte> blob);
		void TryDetachScriptComponent(EntityId nativeId, Entity& entity, const std::string& typeName);

		void EraseSubtreeFromMaps(EntityId native);
		[[nodiscard]] static uint64_t Raw(EntityId id);

		World& _world;
		ResourceManager& _resources;
		RenderSceneBinder& _renderBinding;
		std::unordered_map<uint64_t, EntityId> _toNative{};
		std::unordered_map<uint64_t, uint64_t> _toEditor{};
	};
}
