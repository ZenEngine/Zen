#pragma once
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace zen
{
	class Entity;
	class World;
	class ResourceManager;
	class RenderSceneBinder;

	/**
	* エディタ発 SceneSync メッセージ(生 TCP・長さ前置きフレームの payload)を World へ適用する受信側。
	* wire レイアウトは C# SceneSyncCodec と一致(型コード 1..9、little-endian、string=[i32 len][UTF-8])。
	* EntityId はエディタ採番(越境キー)なので、native EntityId との対応を双方向 map で持つ。
	*
	* World を変更したら <see cref="RenderSceneBinder"/> へ push する(per-entity 同期)。これが描画側
	* (保持型 features)の唯一の更新起点(+dev 初期化)で、毎フレームの World 全走査は存在しない。
	*/
	class SceneSyncWorldApplier final
	{
	public:
		SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder& renderBinding);

		/** 1 メッセージ(payload)を適用する。壊れた/未知のメッセージは無視(寛容)。 */
		void Apply(Span<const std::byte> payload);

		/** エディタ採番 id → native EntityId raw(未知は 0)。選択セット(SetSelection)の越境変換に使う。 */
		[[nodiscard]] uint64_t ToNativeRaw(uint64_t editorId) const;

		/** native EntityId raw → エディタ採番 id(未知は 0)。ピック結果(PickResult)の越境変換に使う。 */
		[[nodiscard]] uint64_t ToEditorId(uint64_t nativeRaw) const;

	private:
		void BeginLoad();
		void EndLoad();
		void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name);
		void Destroy(uint64_t id);
		void Rename(uint64_t id, std::string name);
		void Reparent(uint64_t id, uint64_t parent, int32_t index);
		void AttachComponent(uint64_t id, const std::string& typeName, Span<const std::byte> blob);
		void DetachComponent(uint64_t id, const std::string& typeName);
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
