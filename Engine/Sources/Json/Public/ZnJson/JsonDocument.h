#pragma once

#include <ZnJson/JsonApi.h>
#include <ZnCore/Strings/String.h>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace zen
{
	/**
	* 読み取り専用のJSON DOMノード(非所有のビュー)。生成元の JsonDocument が生存する間だけ有効。
	* RapidJSON を隠蔽する薄いラッパで、内部は rapidjson::Value const* を void* で保持する。
	* 値が存在しない/型が違う場合は各getterが安全に既定値を返す(IsValid()で存在確認できる)。
	*/
	class ZNJSON_API JsonValue
	{
	public:
		JsonValue() = default;

		/** 有効なノードを指しているか(Find等で見つからなければ無効値が返る)。 */
		[[nodiscard]] bool IsValid() const noexcept { return _node != nullptr; }

		[[nodiscard]] bool IsObject() const noexcept;
		[[nodiscard]] bool IsArray() const noexcept;
		[[nodiscard]] bool IsString() const noexcept;
		[[nodiscard]] bool IsBool() const noexcept;
		[[nodiscard]] bool IsNumber() const noexcept;

		//------------------------------------------------------------------
		// オブジェクト
		//------------------------------------------------------------------

		[[nodiscard]] bool HasMember(StringView name) const noexcept;

		/** メンバを取得する。オブジェクトでない/メンバが無い場合は無効値。 */
		[[nodiscard]] JsonValue Find(StringView name) const noexcept;
		[[nodiscard]] JsonValue operator[](StringView name) const noexcept { return Find(name); }

		//------------------------------------------------------------------
		// 配列
		//------------------------------------------------------------------

		/** 配列の要素数(配列でなければ0)。 */
		[[nodiscard]] size_t Size() const noexcept;
		/** 配列の要素。範囲外/配列でない場合は無効値。 */
		[[nodiscard]] JsonValue operator[](size_t index) const noexcept;

		//------------------------------------------------------------------
		// スカラ取得(型不一致なら fallback)
		//------------------------------------------------------------------

		/** 文字列ビュー(UTF-8)。文字列でなければ空。ビューはJsonDocument生存中のみ有効。 */
		[[nodiscard]] StringView AsString() const noexcept;
		[[nodiscard]] bool AsBool(bool fallback = false) const noexcept;
		[[nodiscard]] double AsDouble(double fallback = 0.0) const noexcept;
		[[nodiscard]] int64_t AsInt64(int64_t fallback = 0) const noexcept;

	private:
		friend class JsonDocument;
		explicit JsonValue(const void* node) noexcept : _node{ node } {}

		const void* _node{ nullptr }; // rapidjson::Value const*
	};

	/**
	* JSON文字列をパースして読み取り専用DOM(JsonValue)を提供する。RapidJSON を隠蔽する。
	* 型付きstructへの直接シリアライズは JsonSerializer を、任意JSONの走査はこちらを使う。
	*/
	class ZNJSON_API JsonDocument
	{
	public:
		JsonDocument();
		~JsonDocument();
		JsonDocument(JsonDocument&&) noexcept;
		JsonDocument& operator=(JsonDocument&&) noexcept;

		JsonDocument(const JsonDocument&) = delete;
		JsonDocument& operator=(const JsonDocument&) = delete;

		/** パースする。成功でtrue。失敗時は HasError()/GetError() で詳細を得る。 */
		[[nodiscard]] bool Parse(StringView json);

		[[nodiscard]] bool HasError() const noexcept;
		[[nodiscard]] StringView GetError() const noexcept;
		[[nodiscard]] size_t GetErrorOffset() const noexcept;

		/** ルート値。パース前/失敗時は無効値。 */
		[[nodiscard]] JsonValue Root() const noexcept;

	private:
		class Impl;
		std::unique_ptr<Impl> _impl;
	};
}
