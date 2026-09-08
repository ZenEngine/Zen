#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityId.h>
#include <cstdint>

namespace zen
{
	class World;
	class EntityComponent;
	struct Guid;
	enum class ReflectedKind : uint8_t;

	/**
	* 解決済みのフィールド(束縛のための材料)。<see cref="ResolveComponentField"/> の戻り。
	* size == 0 は memcpy で転送できない型(文字列 / 配列 / アセット参照)。
	*/
	struct ResolvedComponentField final
	{
		EntityComponent* component{ nullptr };
		uint32_t offset{ 0 };
		uint32_t size{ 0 };
		ReflectedKind kind{};

		[[nodiscard]] bool IsValid() const noexcept { return component != nullptr && size != 0; }
	};

	/**
	* 探索だけを行い、書き込み先(コンポーネント + バイトオフセット + 転送サイズ)を返す。
	* 毎フレーム同じ場所へ書く用途は、これで 1 回解決して <see cref="ComponentFieldBindings"/> に持たせる
	* (Read/WriteComponentField は呼ぶたびに探索する = 単発向け)。
	*/
	ZNENGINE_API ResolvedComponentField ResolveComponentField(
		World& world, EntityId entityId, uint32_t componentTypeId, uint32_t fieldId);

	/**
	* リフレクション経由の型消去コンポーネントフィールドアクセス。スクリプト境界(C# の生成アクセサ)などの
	* 「型 ID+フィールド ID+生バイト」しか持てない呼び出し側のための単一の入口。
	*
	* - `componentTypeId` = TypeInfo::GetTypeId()(型名の FNV-1a32)。EntityComponent 派生であること。
	*   検索は多相(派生コンポーネントも一致)で、フィールドは基底を含めて解決する。
	* - `fieldId` = HashReflectedName(フィールド名)。
	* - 転送できるのは blittable な値のみ: プリミティブ/enum/(String・Vector・ResourceRef を内包しない)struct。
	*   `valueSize` はフィールドの実サイズと一致必須(不一致・未対応 kind・不在は false で何もしない)。
	* - ResourceRef(TResourcePtr)は所有ハンドルのため生 memcpy 書き込みが禁止 —— 専用の
	*   Read/WriteComponentAssetRef を使う(書き込みは resourceAssignFn 経由。読みは identity の Guid)。
	* - 書き込み(Write*)は内部で EntityComponent::MarkChanged を呼ぶ=描画反映は binder の
	*   PreRender flush(FlushChangedEntities)が自動で行う(呼び出し側の明示 SyncEntity は不要)。
	*/
	ZNENGINE_API bool HasComponentByTypeId(World& world, EntityId entityId, uint32_t componentTypeId);

	/**
	* エンティティに付いている全コンポーネントの**実型** TypeId を取り付け順で列挙する。
	* 戻り値=実際の個数(capacity 超過分は書かれないが個数には数える)。スクリプト境界の
	* GetComponents()(統一 Component 列挙)用。
	*/
	ZNENGINE_API uint32_t GetComponentTypeIds(
		World& world, EntityId entityId, uint32_t* outTypeIds, uint32_t capacity);

	ZNENGINE_API bool ReadComponentField(
		World& world, EntityId entityId, uint32_t componentTypeId, uint32_t fieldId, void* outValue, uint32_t valueSize);

	ZNENGINE_API bool WriteComponentField(
		World& world, EntityId entityId, uint32_t componentTypeId, uint32_t fieldId, const void* value, uint32_t valueSize);

	ZNENGINE_API bool ReadComponentAssetRef(
		World& world, EntityId entityId, uint32_t componentTypeId, uint32_t fieldId, Guid& outAssetId);

	ZNENGINE_API bool WriteComponentAssetRef(
		World& world, EntityId entityId, uint32_t componentTypeId, uint32_t fieldId, const Guid& assetId);
}
