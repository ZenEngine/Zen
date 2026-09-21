#pragma once
#include <cstdint>

namespace zen
{
	/**
	* オブジェクト参照(`ReflectedKind::EntityRef` / `ComponentRef`)の **ハンドル ⇔ id 変換器**。
	*
	* 参照プロパティは実行時は**ハンドル**で持ち、シリアライズの境界でだけ **id** になる
	* (`Docs/Design/EntityReference.md` §2)。ハンドルは World のセッション内でしか意味を持たないので、
	* シリアライザはハンドルの中身を知らず、変換をこのインターフェースへ委ねる:
	*   - 書き出し: ハンドル → id(cooked local id / エディタのセッション id / 複製元のハンドル値 など、文脈が決める)
	*   - 読み込み: id → ハンドル。参照先がまだ生成されていないことがあるので、実装は**アドレスを控えて後で
	*     書き込んでよい**(控えたアドレスは、対象オブジェクトの動的配列を伸縮するまで有効)
	*
	* 変換器なしでシリアライズした場合、書き出しは id 0(無効)、読み込みはハンドルを**無効のまま**にする
	* (生のハンドル値をそのまま往復させると、別の World で別物を黙って指すため)。
	*
	* ZnCore は Entity を知らないので、ハンドルは型消去したアドレスで渡す。実装側(ZnEngine)が
	* `EntityHandle*` / `ComponentHandle*` へ戻す(`TComponentHandle<T>` は `ComponentHandle` と同じレイアウト)。
	*/
	class ObjectRefTranslator
	{
	public:
		virtual ~ObjectRefTranslator() = default;

		/** `handle` = `const EntityHandle*`。無効/未知のハンドルは 0 を返す。 */
		[[nodiscard]] virtual uint64_t SaveEntityRef(const void* handle) = 0;
		/** `handle` = `EntityHandle*`。`entityId` 0 は「参照なし」。 */
		virtual void LoadEntityRef(void* handle, uint64_t entityId) = 0;

		/** `handle` = `const ComponentHandle*`。無効/未知は両方 0。 */
		virtual void SaveComponentRef(const void* handle, uint64_t& outEntityId, uint64_t& outComponentId) = 0;
		/** `handle` = `ComponentHandle*`。`componentId` 0 は「参照なし」。 */
		virtual void LoadComponentRef(void* handle, uint64_t entityId, uint64_t componentId) = 0;
	};
}
