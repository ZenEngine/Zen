#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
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
		/**
		* Bool がビットフィールドのときのバイト内マスク(0 = 通常)。非 0 のとき offset は格納バイトを指し、
		* 値は 1 バイトの bool として転送する(直書きは WriteReflectedBool 相当 = 自分のビットだけ変える)。
		*/
		uint8_t bitMask{ 0 };
		/**
		* このフィールドへの「正しい書き込み口」(ReflectedField::setterFn)。nullptr = setter 無し。
		* ライブ書き込みはこれがあれば通す —— 直書きでは MarkChanged 以外の副作用(物理シェイプの
		* 再生成など)が丸ごと飛ぶ。ZenHeaderTool が `Set` + フィールド名 の規約で自動的に紐づける。
		*/
		void (*setterFn)(void* object, const void* value){ nullptr };

		[[nodiscard]] bool IsValid() const noexcept { return component != nullptr && size != 0; }
	};

	/**
	* 探索だけを行い、書き込み先(コンポーネント + バイトオフセット + 転送サイズ)を返す。
	* 毎フレーム同じ場所へ書く用途は、これで 1 回解決して <see cref="ComponentFieldBindings"/> に持たせる
	* (Read/WriteComponentField は呼ぶたびに探索する = 単発向け)。
	*/
	ZNENGINE_API ResolvedComponentField ResolveComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, uint64_t componentSerial = 0);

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
	* - 書き込み(Write*)は **setter があれば setter を通す**(ZenHeaderTool が規約で紐づけたもの)。
	*   描画は binder が Sync で丸ごと再導出するので MarkChanged だけで足りるが、物理シェイプの再生成の
	*   ように binder が再導出できない副作用は setter の中にしかない。setter が無いフィールドは直書き。
	*   いずれの経路でも EntityComponent::MarkChanged を呼ぶ = 描画反映は binder の PreRender flush
	*   (FlushChangedEntities)が自動で行う(呼び出し側の明示 SyncEntity は不要)。
	*   **ロード経路(タグ付きシリアライズ)はこの API を使わない** —— 構築途中のコンポーネントで副作用が
	*   走るため、あちらは直書き + 完了後の一括処理が正しい。
	* - **個体の指定**: `componentSerial`(ComponentHandle::serial)≠ 0 なら**その個体**を対象にする(同じ Entity に同型が
	*   複数あっても取り違えない。型 ID は「その個体をどの型として読むか」= フィールドの解決と型検査に使う)。
	*   0 = 「その型の最初の 1 個」(多相一致。個体を問わない呼び出し側 = GetComponent<T>() 相当)。
	*/
	ZNENGINE_API bool HasComponentByTypeId(World& world, EntityHandle entityId, uint32_t componentTypeId);
	/** その型(多相一致)の最初の 1 個の ComponentHandle::serial(無ければ 0)。 */
	ZNENGINE_API uint64_t FindComponentSerialByTypeId(World& world, EntityHandle entityId, uint32_t componentTypeId);
	/** 個体が今もその Entity に付いているか。付いていれば実型の TypeId を返す(居なければ 0)。 */
	ZNENGINE_API uint32_t GetComponentTypeIdBySerial(World& world, EntityHandle entityId, uint64_t componentSerial);

	/**
	* エンティティに付いている全コンポーネントの**実型** TypeId を取り付け順で列挙する。
	* 戻り値=実際の個数(capacity 超過分は書かれないが個数には数える)。スクリプト境界の
	* GetComponents()(統一 Component 列挙)用。
	*/
	ZNENGINE_API uint32_t GetComponentTypeIds(
		World& world, EntityHandle entityId, uint32_t* outTypeIds, uint32_t capacity, uint64_t* outSerials = nullptr);

	ZNENGINE_API bool ReadComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, void* outValue, uint32_t valueSize,
		uint64_t componentSerial = 0);

	ZNENGINE_API bool WriteComponentField(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, const void* value, uint32_t valueSize,
		uint64_t componentSerial = 0);

	ZNENGINE_API bool ReadComponentAssetRef(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, Guid& outResourceId,
		uint64_t componentSerial = 0);

	ZNENGINE_API bool WriteComponentAssetRef(
		World& world, EntityHandle entityId, uint32_t componentTypeId, uint32_t fieldId, const Guid& assetId,
		uint64_t componentSerial = 0);
}
