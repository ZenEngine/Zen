#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry / ViewportId
#include <ZnCore/Misc/Guid.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class Entity;
	class IViewportClient;
	class ResourceManager;
	class World;

	/**
	* コンテンツブラウザからビューポートへのドラッグ中の**配置プレビュー**。
	* エディタの PlacementPreviewBegin/Move/End(EditorLinkMessages.h)を受け、ゴースト
	* (プレビュー用エンティティ)を World に生成してカーソルレイと接地平面(Y=0)の交点へ追従させ、
	* 交点を PlacementPreviewTransformMsg でエディタへ返す。エディタはドロップ時にその位置で
	* 正規経路(SceneSpawn/AttachComponent)の実体化を行い、ゴーストは End で破棄される。
	* ゴーストは SceneSync の id 対応表に載らない = 選択/ピック/書き戻しの対象にならない(意図)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API AssetPlacementSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		// 描画反映は変更マーク(MarkChanged / World::AddChangedEntity)→ binder の PreRender flush に
		// 一本化したため、RenderSceneBinder への直接依存は持たない。
		AssetPlacementSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
			IViewportClient& client, ViewportContextRegistry& viewports,
			TickScheduler& tickScheduler) noexcept;
		~AssetPlacementSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

	private:
		void BeginPreview(const Guid& assetGuid, uint32_t assetType);
		void EndPreview();
		void UpdatePreview();                    // PreRender: レイ交点計算 → ゴースト追従 → エディタへ交点送信
		void UpdatePrefabResolve(); // Prefab: ResPrefab ロード → spawn → 参照メッシュ解決の反映(マークのみ)

		World& _world;
		ResourceManager& _resources;
		IViewportClient& _client;
		ViewportContextRegistry& _viewports;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };

		TickFunction _updateTick{};

		bool _active{ false };
		bool _meshResolved{ false };            // StaticMesh: メッシュ解決済み / Prefab: 参照メッシュ全件解決済み
		bool _prefabSpawned{ false };           // Prefab: ResPrefab ロード完了 → ゴースト配下へ実体化済み
		int _retryCountdown{ 0 };
		float _u{ 0.5f };
		float _v{ 0.5f };
		uint32_t _assetType{ 0 };
		Guid _assetGuid{};
		std::vector<Guid> _prefabMeshGuids{};   // spawn 時に収集した参照メッシュ(解決待ちポーリング用)
		EntityId _ghost{};
	};
}
