#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/Entity/EntityAssembly.h>  // ObjectRefLookup
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h>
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
	* ここは型付き op の適用のみ。EntityHandle はエディタ採番(越境キー)なので、native EntityHandle との
	* 対応を双方向 map で持つ。
	*
	* World を変更したら <see cref="RenderSceneBinder"/> へ push する(per-entity 同期)。これが描画側
	* (保持型 features)の唯一の更新起点(+dev 初期化)で、毎フレームの World 全走査は存在しない。
	*
	* コンポーネントの組み立て(型名の振り分け・upsert・ZTFS 適用・スクリプトのアンカー+sink 通知)は
	* Engine の EntityAssembly(cooked 実体化と共通の入口)に委ね、ここはエディタ id ⇄ native id の写像と
	* メッセージ→操作の対応だけを持つ。
	*/
	class SceneSyncWorldApplier final
	{
	public:
		// 公開メソッドは個別に export する(class ごと export すると STL メンバで C4251)。単体テスト(EditorRuntimeTests)が直接叩く。
		/** renderBinding = 描画結線。nullptr = 描画無し(ヘッドレスの単体テスト。World への適用だけを確かめる)。 */
		ZNEDITORRUNTIME_API SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder* renderBinding);

		//--- 型付き op(SceneSyncSubsystem が typeKey で振り分けて呼ぶ)---
		ZNEDITORRUNTIME_API void BeginLoad();
		ZNEDITORRUNTIME_API void EndLoad();
		ZNEDITORRUNTIME_API void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, bool visible = true);
		ZNEDITORRUNTIME_API void Destroy(uint64_t id);
		ZNEDITORRUNTIME_API void Rename(uint64_t id, std::string name);
		ZNEDITORRUNTIME_API void Reparent(uint64_t id, uint64_t parent, int32_t index);
		/** 可視性(永続 Visible + 一時 EditorHidden)。階層合成と描画追従は World/binder が行う。 */
		ZNEDITORRUNTIME_API void SetVisibility(uint64_t id, bool visible, bool editorHidden);
		/**
		* **個体はエディタのコンポーネント id で識別する**(同じ Entity に同型を複数持てる):
		*  - 既に対応表に居る id(その Entity に付いたまま・同じ型)= その個体の値の更新。
		*  - 初めて見る id = 同じ型が既に付いていても**新しい個体**として足す。
		*  - componentId == 0(旧送信側)だけが「その型の最初の 1 個」への upsert。
		*
		* componentId = エディタのセッションのコンポーネント id(オブジェクト参照の解決キー。0 = 参照されない)。
		* blob の中のオブジェクト参照は、この applier の対応表(エディタ id → 実行時ハンドル)でハンドルへ変換する。
		* 相手がまだ届いていない参照は無効のまま残る — エディタが、相手を送った後に参照元を送り直す契約
		* (スナップショットの 2 パス目 / 個体が(再)出現したときの参照元の再送。SceneSyncService)。
		*/
		ZNEDITORRUNTIME_API void AttachComponent(uint64_t id, const std::string& typeName, Span<const std::byte> blob, uint64_t componentId = 0);
		/** componentId ≠ 0 = その個体を外す。0(旧送信側)= その型の最初の 1 個。 */
		ZNEDITORRUNTIME_API void DetachComponent(uint64_t id, const std::string& typeName, uint64_t componentId = 0);
		/** エンティティ完成(Spawn + 全 AttachComponent の後)。World::NotifyEntityReady = cooked 実体化と同じ完成契約。 */
		ZNEDITORRUNTIME_API void EntityReady(uint64_t id);
		/** Guid → cooked 絶対パス登録+ホットリロード再解決(binder 単一入口+プレビュー通知)。 */
		ZNEDITORRUNTIME_API void RegisterAssetPath(const Guid& asset, std::u8string_view absolutePath);

		/** エディタ採番 id → native EntityHandle raw(未知は 0)。選択セット(SetSelection)の越境変換に使う。 */
		[[nodiscard]] ZNEDITORRUNTIME_API uint64_t ToNativeRaw(uint64_t editorId) const;

		/** native EntityHandle raw → エディタ採番 id(未知は 0)。ピック結果(PickResult)の越境変換に使う。 */
		[[nodiscard]] ZNEDITORRUNTIME_API uint64_t ToEditorId(uint64_t nativeRaw) const;

		/** 実行時コンポーネント → エディタのコンポーネント id(未知は 0)。ビューポートでの編集の書き戻し先に使う。 */
		[[nodiscard]] ZNEDITORRUNTIME_API uint64_t ToEditorComponentId(ComponentHandle component) const;

	private:
		/** エディタ id → 実行時ハンドル(オブジェクト参照の適用)。未知の id は無効ハンドル。書き出し方向は使わない。 */
		class EditorIdRefs final : public ObjectRefTranslator, public ObjectRefLookup
		{
		public:
			explicit EditorIdRefs(const SceneSyncWorldApplier& owner) : _owner{ owner } {}
			[[nodiscard]] uint64_t SaveEntityRef(const void*) override { return 0; }
			void SaveComponentRef(const void*, uint64_t& outEntityId, uint64_t& outComponentId) override
			{
				outEntityId = 0;
				outComponentId = 0;
			}
			void LoadEntityRef(void* handle, uint64_t entityId) override;
			[[nodiscard]] EntityHandle FindEntity(uint64_t entityId) const override;
			[[nodiscard]] ComponentHandle FindComponent(uint64_t componentId) const override;
			void LoadComponentRef(void* handle, uint64_t entityId, uint64_t componentId) override;

		private:
			const SceneSyncWorldApplier& _owner;
		};

		void EraseSubtreeFromMaps(EntityHandle native);
		[[nodiscard]] static uint64_t Raw(EntityHandle id);

		World& _world;
		ResourceManager& _resources;
		RenderSceneBinder* _renderBinding; // nullptr = 描画無し
		std::unordered_map<uint64_t, EntityHandle> _toNative{};
		std::unordered_map<uint64_t, uint64_t> _toEditor{};
		// エディタのコンポーネント id → 実行時ハンドル。失効したハンドルは解決時に nullptr になるだけなので、
		// 破棄のたびには掃除しない(BeginLoad で畳む。同じ id の再 Attach は上書き)。
		std::unordered_map<uint64_t, ComponentHandle> _componentToNative{};
		bool _inLoadBatch{ false }; // BeginLoad で開いた attach バッチを EndLoad で閉じる
	};
}
