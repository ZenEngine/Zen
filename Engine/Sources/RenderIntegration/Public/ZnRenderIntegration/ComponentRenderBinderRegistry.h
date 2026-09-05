#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderIntegration/ComponentRenderBinder.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class TypeInfo;

	/** コンポーネント型 1 件ぶんの binder 登録。 */
	struct ComponentRenderBinderRegistration final
	{
		const TypeInfo* type{ nullptr };            // 対象 component 型(派生も含めてマッチ)
		ComponentRenderBinderFactory factory{ nullptr };
	};

	/**
	* 「component 型 → 描画 binder の生成関数」の登録面(**グローバルサービス**。EditorIconRegistry と同格)。
	* RenderSceneBinder は生成時にここを読み、登録された全 binder を自分用に 1 つずつ生成する。
	*
	* - 登録: 起動時に <see cref="RegisterEngineComponentRenderBinders"/>(明示登録。static 登録は不採用)。
	*   プラグイン/上位モジュールは Register で自型の binder を足せる(1 型追加 = binder クラス 1 つ+登録 1 行。
	*   RenderSceneBinder / RenderScene 側の編集は不要)。
	* - 型解決: 完全一致優先 → 基底チェーン(TypeInfo::GetSuper)を辿って最初に登録のある型。
	*   例: LightComponent の binder は Point/Spot/Directional 全てにマッチする。
	* - 世代: Register のたびに進む。RenderSceneBinder は型解決キャッシュをこの世代で無効化する
	*   (後から登録された binder も既存 World に効く)。
	*/
	class ZNRENDERINTEGRATION_API ComponentRenderBinderRegistry final
	{
	public:
		[[nodiscard]] static ComponentRenderBinderRegistry& Get() noexcept;

		ComponentRenderBinderRegistry(const ComponentRenderBinderRegistry&) = delete;
		ComponentRenderBinderRegistry& operator=(const ComponentRenderBinderRegistry&) = delete;

		/** 登録(同一型の再登録は上書き = 冪等)。 */
		void Register(const TypeInfo& type, ComponentRenderBinderFactory factory);

		/** 登録を全て外す(テスト用)。 */
		void Clear();

		[[nodiscard]] const std::vector<ComponentRenderBinderRegistration>& Registrations() const noexcept { return _registrations; }
		[[nodiscard]] size_t Count() const noexcept { return _registrations.size(); }
		[[nodiscard]] uint32_t Generation() const noexcept { return _generation; }

		/**
		* component 型に対応する登録の index(完全一致優先 → 基底チェーン)。無ければ -1。
		* 生成済み binder 群は登録順と同じ並びなので、index で binder を引ける。
		*/
		[[nodiscard]] int32_t FindIndex(const TypeInfo& type) const noexcept;

	private:
		ComponentRenderBinderRegistry() = default;

		std::vector<ComponentRenderBinderRegistration> _registrations{};
		uint32_t _generation{ 1 };
	};

	/**
	* エンジン標準の binder 群(StaticMesh / SkinnedMesh / Light / SkyAtmosphere / VolumetricClouds /
	* VolumetricFog / FogVolume / ReflectionProbe / Decal / Terrain / Ocean)を登録する。
	* 起動時に 1 回(RegisterEngineEditorIcons と同じ場所)。冪等。
	*/
	ZNRENDERINTEGRATION_API void RegisterEngineComponentRenderBinders();
}
