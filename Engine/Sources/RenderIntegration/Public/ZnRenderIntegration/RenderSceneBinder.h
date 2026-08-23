#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldObserver.h>     // World の直接操作(destroy/detach)でも binding をリークさせない
#include <ZnRenderer/RenderScene.h>            // features(handle 型含む)は scene が所有
#include <ZnCore/Misc/Guid.h>                 // OnAssetPathRegistered(const Guid&)
#include <ZnCore/Math/Vector3.h>              // ComponentBinding::probePosition(値保持)
#include <ZnCore/Containers/Span.h>           // SetSelectedEntities(複数選択の EntityId 群)
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class Entity;
	class EntityComponent;
	class SkinnedMeshComponent;
	class ISkinnedPoseSource;
	class StaticMeshComponent;
	class LightComponent;
	class SkyAtmosphereComponent;
	class ReflectionProbeComponent;
	class DecalComponent;
	class World;
	class ResourceManager;
	class RenderResourceBridge;
	struct EditorIconRegistration;
	struct Matrix44f;
	struct Vector3f;
	struct Quaternion;

	/**
	* World(シーンの真実)と RenderScene(render features・保持型)の**唯一の橋渡し**。 /
	* O3DE の FeatureProcessor handle 取得に相当する結線層で、component reflection(Cast)・参照 Guid の解決・
	* GPU レコードの組み立てをここに閉じ込める。render features は World / reflection / ResourceManager を
	* 知らず(循環回避)、ループ(EngineLoop)は毎フレームの抽出をしない(旧 CollectAndUpload* の置き換え)。
	*
	* GPU 化(Guid→GPU 実体)は `RenderResourceBridge`(EngineLoop 所有・注入)が担い、本クラスは
	* **コンポーネント同期に専念**する(O3DE の AtomLyIntegration と同形)。個々の feature processor は
	* scene 経由で内部解決し、結線層の API を Renderer 内部構造に寄せない。
	* 既定マテリアルは bridge の fallback(使用時読み=初期化順序に依存しない)。
	*
	* 更新は **mark → flush(変更駆動)**: 変更した側はコンポーネントのセッター(内部で
	* EntityComponent::MarkChanged)か World::AddChangedEntity で「変更した」とマークするだけでよく、
	* 本クラスの <see cref="FlushChangedEntities"/>(毎フレーム PreRender・描画発行より前)が World の
	* 変更リストを引き取って <see cref="SyncEntity"/> する。粒度は per-entity(entity 全体を再導出) —
	* TransformComponent の変更が sibling の mesh/light の transform に波及するため、field 単位の
	* dirty 機構なしで正しくなる。親 transform 変更 → 子の追従は SyncEntity のサブツリー再帰が担保する。
	*
	* handle は component に持たせず **side table**(runtime ComponentID → binding)で持つ(component は
	* reflection 対象の純データのまま)。EntityId → ComponentID 群の索引で diff/解放する。
	*
	* さらに <see cref="WorldObserver"/> として World を購読する(ctor/dtor の RAII 登録)。SceneSync を
	* 経ない直接操作(`World::DestroyEntity` / `Entity::DestroyComponent`)でも binding が自動で解放される
	* =後始末が呼び出し側のプロトコル頼みにならない。
	*/
	class ZNRENDERINTEGRATION_API RenderSceneBinder final : public WorldObserver
	{
	public:
		RenderSceneBinder(World& world, RenderScene& scene, ResourceManager& resources,
			RenderResourceBridge& bridge);

		RenderSceneBinder(const RenderSceneBinder&) = delete;
		RenderSceneBinder& operator=(const RenderSceneBinder&) = delete;
		~RenderSceneBinder();

		/**
		* World の変更リスト(セッターの MarkChanged / 構造変更の AddChangedEntity が積む)を消費して
		* <see cref="SyncEntity"/> する(毎フレーム PreRender・描画発行より前に 1 回。所有側が呼ぶ)。
		* リストを引き取った**直後に** change tick を前進させるので、flush 中(binder の解決書き戻し)〜
		* 以降のマークは次フレームの flush が拾う(取り零しなし)。重複 Entity はここで除く。
		*/
		void FlushChangedEntities();

		/** entity 破棄: その全 binding を解放する。未登録 id は no-op(冪等)。 */
		void RemoveEntity(EntityId id);

		/** レベル全消し(BeginLoad): 全 binding を解放する。World 側の破棄より**先に**呼ぶこと。 */
		void Reset();

		/**
		* アセットパス登録(RegisterAssetPath)後の無効化・再解決の**単一入口**。applier は
		* `ResourceManager::RegisterGuidPath` とこれを呼ぶだけでよい(型別の手続きはここに閉じる):
		*  - 正本 Resource を detach(ホットリロード。旧世代は参照が生かし再バインドで自然死)
		*  - material なら結線キャッシュ破棄+全メッシュ再同期 / texture なら参照マテリアルの再解決
		*  - mesh なら参照 StaticMesh の再同期(SyncMesh の staleness 規則が新世代へ差し替える)
		*  - attach 時未解決の参照の再試行
		*/
		void OnAssetPathRegistered(const Guid& guid);

		/**
		* GPU ピッキング結果(PickingPass の pickingId)→ エンティティ(EntityId raw)の解決。
		* 0 / 未登録は 0 を返す(何もない)。採番はメッシュ binding 生成時にここが行う。
		*/
		[[nodiscard]] uint64_t ResolvePickingId(uint32_t pickingId) const;

		/**
		* スキンインスタンスの今フレーム状態を確定する(フレームに 1 回・描画より前。EngineLoop が呼ぶ):
		* SkinningFeature::BeginFrame(ping-pong flip)→ 各 SkinnedMesh binding について
		*  - animation(null 可)からポーズ palette を引いて SetPalette(無ければ identity=変形なし)
		*  - swept 境界(前∪現ポーズ)or cook の量子化 AABB(フォールバック)を MeshFeature へ push
		*  - 離散 LOD の選択(画面被覆率 = 境界球半径 / (距離 × tan(fovY/2))。SkinnedMeshLod.md)
		* アニメ評価(PreRender tick)より後に呼ぶこと。
		*/

		/**
		* スキンメッシュ離散 LOD 選択の視点(invalid = LOD0 固定)。
		* 優先順: r.SkinnedMesh.ForceLod(グローバルデバッグ)> forceLod(視点別=プレビュー窓の
		* preview.lod 等)> 画面被覆率の自動選択。
		*/
		struct SkinnedLodView final
		{
			Vector3f position{ 0.0f, 0.0f, 0.0f };
			float tanHalfFovY{ 0.5773503f }; // 60deg 相当
			bool valid{ false };
			int32_t forceLod{ -1 };          // -1 = 自動
		};

		void UpdateSkinnedFrames(uint64_t frameIndex, const ISkinnedPoseSource* animation = nullptr,
			const SkinnedLodView& lodView = SkinnedLodView{});

		/**
		* 選択セットを差し替える(複数選択)。全メッシュの選択を解除してから、指定エンティティの
		* メッシュ binding に選択フラグを立てる(選択アウトラインのマスク描画対象になる)。
		* 空 Span = 選択解除のみ。エディタの選択同期(将来の IPC)がここを呼ぶ。
		*/
		void SetSelectedEntities(Span<const uint64_t> entityRaws);

		//--- WorldObserver(World の直接操作でも binding をリークさせない自動後始末)---
		void OnEntityDestroyed(EntityId id, Entity& entity) override;
		void OnComponentRemoving(EntityId id, Entity& entity, EntityComponent& component) override;

		/**
		* entity の**完成**(component が全て付き、値も適用済み)。Engine 内で組み立てた entity
		* (Prefab の実体化など)を描画へ乗せる。OnComponentAdded ではフィールドがまだ初期値なので使えない。
		*/
		void OnEntityReady(EntityId id, Entity& entity) override;

	private:
		/**
		* entity の現況(components)と手持ちの binding を突き合わせ、acquire/update/release する。
		* **entity 全体を再導出**するので、TransformComponent だけが変わった場合も mesh/light の transform が
		* 追随し、末尾で子孫へ再帰する(親 transform 変更の伝播)。外部からの更新依頼は MarkChanged →
		* FlushChangedEntities に一本化した(直呼びは binder 内部と WorldObserver 通知のみ)。
		*/
		void SyncEntity(Entity& entity, EntityId id);

		/** 1 component ぶんの描画側 handle(kind で使い分け)。 */
		struct ComponentBinding final
		{
			enum class Kind : uint8_t
			{
				StaticMesh,
				SkinnedMesh,
				PointLight,
				SpotLight,
				DirectionalLight,
				SkyAtmosphere,
				ReflectionProbe,
				Decal,
				// アイコンのみの component(他の描画結線を持たない。例: CameraComponent)。
				// アイコン handle 自体は kind 非依存の側面データ(icon/iconPickingId)で全 kind が持てる。
				EditorIcon,
			};

			Kind kind{ Kind::StaticMesh };
			MeshHandle mesh{};                          // StaticMesh / SkinnedMesh(無効=raw0 なら未取得)
			SkinningHandle skinning{};                  // SkinnedMesh: スキン済み VB×2+palette の所有単位
			PointLightHandle pointLight{};              // PointLight
			SpotLightHandle spotLight{};                // SpotLight
			DirectionalLightHandle directionalLight{};  // DirectionalLight
			ReflectionProbeHandle reflectionProbe{};    // ReflectionProbe(複数可・feature がスロット保持)
			DecalHandle decal{};                        // Decal(複数可・feature がスロット保持)
			// エディタ開発アイコン(kind 非依存の側面データ。EditorIconRegistry に登録のある component 型
			// だけ有効。iconPickingId はアイコン専用の採番 = メッシュの pickingId とは別)。
			EditorIconHandle icon{};
			uint32_t iconPickingId{ 0 };
			Vector3f probePosition{};                   // ReflectionProbe: 直近要求位置(移動検出=再キャプチャ判定用)
			uint32_t pickingId{ 0 };                    // StaticMesh: GPU ピッキング ID(採番はここ。0 = 未採番)
			bool unresolvedRefs{ false };               // StaticMesh: mesh/材料の参照に未解決がある(RegisterAssetPath で再試行)
			uint64_t entityRaw{ 0 };                    // 所属 entity(RetryUnresolvedMeshes が SyncEntity し直す用)
			// SkinnedMesh: 離散 LOD(選択は UpdateSkinnedFrames。SkinnedMeshLod.md)。
			uint32_t skinnedLod{ 0 };
			// SkinnedMesh: 前フレームにポーズ供給(BuildPalette=true)で SetPalette したか。
			// 供給停止の遷移で identity へ明示的に戻すための状態(SetPalette は永続のため)。
			bool skinnedPaletteDriven{ false };
			// SkinnedMesh: LOD 切替時の SetMesh 用 slot 結線キャッシュ(Sync 時に確定・全 LOD 共有)。
			std::vector<MeshMaterialBinding> skinnedSlotMaterials{};
		};

		/** 現況 component 1 個を upsert する。追跡対象なら true(参照なしの mesh 等は false)。 */
		bool SyncComponent(EntityComponent& component,
			const Matrix44f& transform, const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw);
		bool SyncMesh(StaticMeshComponent& component, const Matrix44f& transform, uint64_t entityRaw);
		bool SyncSkinnedMesh(SkinnedMeshComponent& component, const Matrix44f& transform, uint64_t entityRaw);
		void SyncLight(LightComponent& component,
			const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw);
		void SyncSkyAtmosphere(SkyAtmosphereComponent& component, const Quaternion& rotation, uint64_t entityRaw);
		void SyncReflectionProbe(ReflectionProbeComponent& component,
			const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw);
		void SyncDecal(DecalComponent& component,
			const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw);

		/**
		* エディタ開発アイコンの upsert(EditorIconRegistry に登録のある component 型のみ)。
		* 既存 binding(ライト等)には側面データとして足し、無ければ Kind::EditorIcon の binding を作る。
		* アイコンの pickingId は対象 entity へ解決される(クリック = entity 選択)。
		*/
		void SyncEditorIcon(EntityComponent& component, const EditorIconRegistration& registration,
			const Vector3f& translation, uint64_t entityRaw, bool trackedByKind);

		/** binding を(あれば)解放して外す。未登録は no-op(冪等)。 */
		void ReleaseComponent(uint64_t componentId);

		/**
		* 参照(mesh / override material)が未解決の binding を再同期する
		* (attach 時に解決できなかった Guid の再試行。OnAssetPathRegistered から呼ばれる)。
		*/
		void RetryUnresolvedMeshes();

		/**
		* テクスチャ直参照が未解決の **Decal binding だけ**を再同期する(texture Ready 通知用)。
		* mesh は material の Ready が別途届く設計なので、texture Ready で全 mesh を再同期してはならない
		* (Sponza 級だと O(テクスチャ数×エンティティ数×子孫) のストームでメインスレッドが固まる)。
		*/
		void RetryUnresolvedDecals();

		/**
		* mesh(guid)の Ready/reload で「その guid を参照する entity だけ」を再同期する。
		* 全再同期は初期ロードで O(メッシュ数×エンティティ数×子孫) のストームになるため使わない。
		* 参照判定は component 側の AssetId(未解決 binding も component が guid を保持している)。
		*/
		void ResyncEntitiesReferencingMesh(const Guid& id);

		/**
		* material(guid)の Ready で「未解決 slot を持ち、かつその guid を参照する entity だけ」を再同期する
		* (参照 = override 列 or 解決済みメッシュの既定列)。reload の引き直しは InvalidateMaterial 側の責務。
		*/
		void ResyncUnresolvedReferencingMaterial(const Guid& id);

		/**
		* マテリアル(Guid)の結線キャッシュを破棄し、全メッシュを再同期する(ホットリロード用)。
		* 次の解決で ResMaterial の新しいパラメータ/シェーダから PSO とオフセットを引き直す。
		*/
		void InvalidateMaterial(const Guid& guid);

		/** 全 StaticMesh binding の entity を SyncEntity し直す(結線引き直しの共通経路)。 */
		void ResyncAllStaticMeshEntities();

		/** 非同期ロードの Ready(Hard 閉包込み)通知。fallback で描き始めた消費側をここで完成させる。 */
		void OnResourceReady(const Guid& id, uint32_t typeId);

		World& _world;                              // 非所有(EngineLoop が所有)
		MeshFeature& _meshFeature;                  // 実体は scene が所有(ctor で引き当て)
		SkinningFeature& _skinningFeature;          // 同上(スキン済み VB×2+palette)
		PointLightFeature& _pointLights;            // 同上
		SpotLightFeature& _spotLights;              // 同上
		DirectionalLightFeature& _directionalLights; // 同上
		SkyAtmosphereFeature& _skyAtmosphere;       // 同上(単一レコード)
		ReflectionProbeFeature& _reflectionProbe;   // 同上(単一プローブ・キャプチャ要求を積む)
		DecalFeature& _decals;                      // 同上(G-Buffer デカール)
		EditorIconFeature& _editorIcons;            // 同上(エディタ開発アイコン)
		ResourceManager& _resources;
		RenderResourceBridge& _bridge; // Guid→GPU 実体(EngineLoop 所有・非所有参照)
		uint32_t _resourceReadyToken{ 0 }; // ResourceManager の Ready リスナー(ctor 登録・dtor 解除)

		std::vector<EntityId> _changedFlushScratch{}; // FlushChangedEntities の引き取り先(容量再利用)
		std::unordered_map<uint64_t, ComponentBinding> _components{};    // runtime ComponentID → binding
		std::unordered_map<uint64_t, std::vector<uint64_t>> _entities{}; // EntityId raw → ComponentID 群(diff/解放用)
		std::unordered_map<uint32_t, uint64_t> _pickingEntities{};       // pickingId → EntityId raw(GPU ピッキングの解決)
		uint32_t _nextPickingId{ 1 };                                    // ピッキング ID 採番(0 = 無効なので 1 始まり)
	};
}
