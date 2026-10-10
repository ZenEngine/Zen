#pragma once
#include <ZnFileSystem/FileSystemApi.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ZnCore/Containers/Span.h>
#include <type_traits>
#include <utility>
#include <vector>

/**
* バイナリシリアライザ。
*
* 設計方針:
* - 方向(読み/書き)は実行時フラグではなく「型」(BinaryWriter / BinaryReader)。
*   それでもユーザーが書くのは1つのテンプレート関数で、virtual呼び出しも実行時分岐もない。
* - 非対称な処理が必要な箇所だけ if constexpr (Ar::IsLoading) でコンパイル時に分岐する。
* - バージョンは後付けではなく標準装備。ファイルヘッダ(magic + version)を必ず持ち、
*   読み込み側は ar.GetVersion() で互換処理を書く。
* - 読み込みは全読みしたバッファに対する境界チェック付きアクセス。壊れたファイルで
*   バッファ外を読むことはなく、エラーは粘着フラグで伝播する(最後に1回チェックすればよい)。
*
* 使い方:
*   struct Item
*   {
*       uint32_t id;
*       String name;
*
*       template<typename Ar>
*       void Serialize(Ar& ar)
*       {
*           ar(id, name);
*       }
*   };
*
*   struct PlayerData
*   {
*       int32_t health{};
*       float stamina{};
*       std::vector<Item> items;
*
*       template<typename Ar>
*       void Serialize(Ar& ar)
*       {
*           ar(health, items);
*           if (ar.GetVersion() >= 2)
*           {
*               ar(stamina); // v2で追加されたフィールド。旧ファイルはデフォルト値のまま。
*           }
*           if constexpr (Ar::IsLoading)
*           {
*               // 読み込み後にだけ必要な処理(キャッシュ再構築など)。
*           }
*       }
*   };
*
*   // 保存
*   BinaryWriter writer{ 2 }; // 引数はバージョン
*   writer(player);
*   bool saved = SaveArchiveToFile(writer, u8"Saved/Player.bin");
*
*   // 読み込み
*   std::optional<BinaryReader> reader = LoadArchiveFromFile(u8"Saved/Player.bin");
*   if (reader)
*   {
*       (*reader)(player);
*       bool ok = !reader->HasError();
*   }
*
* 制約: テンプレートベースのため、コンパイル境界を越えて「任意のアーカイブ」を渡すことはできない
* バックエンドは現状2つだけなので問題にならない。
* 必要になったら型消去アダプタを足せばよい。
*/
namespace zen
{
	template<typename T>
	struct NameValuePair final
	{
		const char8_t* name;
		T& value;
	};

	template<typename T>
	[[nodiscard]] constexpr NameValuePair<T> MakeNameValuePair(
		const char8_t* name,
		T& value) noexcept
	{
		return NameValuePair<T>{ name, value };
	}

	/** 共通部分(エラー・バージョン・可変長エントリポイント)。CRTPでvirtualを避ける。 */
	template<typename TDerived>
	class TBinaryArchive
	{
	public:
		[[nodiscard]] bool HasError() const noexcept { return _hasError; }

		/** 一度エラーになったら以降のシリアライズはすべて無視される。 */
		void SetError() noexcept { _hasError = true; }

		/** ファイルヘッダに記録される/されていたバージョン。読み込み互換処理に使う。 */
		[[nodiscard]] uint32_t GetVersion() const noexcept { return _version; }

		/** ar(a, b, c, ...) で列挙した順にシリアライズする。 */
		template<typename... Values>
		TDerived& operator()(Values&&... values)
		{
			TDerived& self{ static_cast<TDerived&>(*this) };
			(SerializeValue(self, std::forward<Values>(values)), ...);
			return self;
		}

	protected:
		uint32_t _version{ 0 };
		bool _hasError{ false };
	};

	//----------------------------------------------------------------------
	// 書き込み
	//----------------------------------------------------------------------

	class BinaryWriter final : public TBinaryArchive<BinaryWriter>
	{
	public:
		static constexpr bool IsLoading{ false };

		explicit BinaryWriter(uint32_t version = 0)
		{
			_version = version;
			_buffer.reserve(4 * 1024);
		}

		void SerializeBytes(const void* data, size_t sizeInBytes)
		{
			if (HasError() || sizeInBytes == 0)
			{
				return;
			}
			const std::byte* bytes{ static_cast<const std::byte*>(data) };
			_buffer.insert(_buffer.end(), bytes, bytes + sizeInBytes);
		}

		[[nodiscard]] zen::Span<const std::byte> GetData() const noexcept { return _buffer; }

		/** 現在の書き込み位置(=これまでに書いたバイト数)。サイズの後書き(Patch)に使う。 */
		[[nodiscard]] size_t Tell() const noexcept { return _buffer.size(); }

		/** 書き込み済み領域を上書きする(タグ付きシリアライズのペイロードサイズ後書き用)。 */
		void PatchBytes(size_t offset, const void* data, size_t sizeInBytes)
		{
			if (HasError())
			{
				return;
			}
			if (offset + sizeInBytes > _buffer.size())
			{
				SetError();
				return;
			}
			std::memcpy(_buffer.data() + offset, data, sizeInBytes);
		}

	private:
		std::vector<std::byte> _buffer{};
	};

	//----------------------------------------------------------------------
	// 読み込み(全読みバッファ + 境界チェック)
	//----------------------------------------------------------------------

	class BinaryReader final : public TBinaryArchive<BinaryReader>
	{
	public:
		static constexpr bool IsLoading{ true };

		BinaryReader(std::vector<std::byte> data, size_t startOffset, uint32_t version)
			: _buffer{ std::move(data) }
			, _position{ startOffset }
		{
			_version = version;
		}

		void SerializeBytes(void* data, size_t sizeInBytes)
		{
			if (HasError() || sizeInBytes == 0)
			{
				return;
			}
			if (sizeInBytes > _buffer.size() - _position)
			{
				// データ不足(切り詰め・破損)。以降の値はゼロのまま返す。
				SetError();
				std::memset(data, 0, sizeInBytes);
				return;
			}
			std::memcpy(data, _buffer.data() + _position, sizeInBytes);
			_position += sizeInBytes;
		}

		[[nodiscard]] size_t GetRemainingBytes() const noexcept { return _buffer.size() - _position; }
		/** 今の読み位置(先頭からのバイト数)。記録の境目を控えて、元のバイト列から切り出すときに使う。 */
		[[nodiscard]] size_t GetPosition() const noexcept { return _position; }

		/** 指定バイト数を読み飛ばす(未知フィールドのスキップ用)。 */
		void Skip(size_t sizeInBytes)
		{
			if (HasError())
			{
				return;
			}
			if (sizeInBytes > GetRemainingBytes())
			{
				SetError();
				return;
			}
			_position += sizeInBytes;
		}

	private:
		std::vector<std::byte> _buffer{};
		size_t _position{ 0 };
	};

	//----------------------------------------------------------------------
	// 型ごとのシリアライズ(カスタマイズポイント)
	//----------------------------------------------------------------------

	template<typename TArchive, typename T>
	concept HasMemberSerialize = requires(TArchive& archive, T& value)
	{
		value.Serialize(archive);
	};

	/** 基本ディスパッチ: メンバSerialize > 算術/enum。それ以外はコンパイルエラー。 */
	template<typename TArchive, typename T>
	void SerializeValue(TArchive& archive, T& value)
	{
		if constexpr (HasMemberSerialize<TArchive, T>)
		{
			value.Serialize(archive);
		}
		else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
		{
			archive.SerializeBytes(&value, sizeof(T));
		}
		else
		{
			static_assert(sizeof(T) == 0,
				"この型のシリアライズ方法が定義されていません。template<typename Ar> void Serialize(Ar&) メンバ関数を実装してください。");
		}
	}

	template<typename TArchive, typename T>
	void SerializeValue(TArchive& archive, NameValuePair<T> field)
	{
		SerializeValue(archive, field.value);
	}

	template<typename TArchive>
	void SerializeValue(TArchive& archive, String& value)
	{
		uint32_t length{ static_cast<uint32_t>(value.size()) };
		SerializeValue(archive, length);

		if constexpr (TArchive::IsLoading)
		{
			// 破損データによる巨大確保を防ぐ。残量より長い文字列は物理的に存在しない。
			if (length > archive.GetRemainingBytes())
			{
				archive.SetError();
				value.clear();
				return;
			}
			value.resize(length);
		}

		if (length > 0)
		{
			archive.SerializeBytes(value.data(), length);
		}
	}

	template<typename TArchive, typename T>
	void SerializeValue(TArchive& archive, std::vector<T>& value)
	{
		uint32_t count{ static_cast<uint32_t>(value.size()) };
		SerializeValue(archive, count);

		if constexpr (TArchive::IsLoading)
		{
			// 要素数 × 最低1バイトすら残っていないなら破損。
			if (count > archive.GetRemainingBytes())
			{
				archive.SetError();
				value.clear();
				return;
			}
			value.resize(count);
		}

		// 算術/enumは一括コピー。それ以外は要素ごと(パディングや非自明型を生で書かないため)。
		if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
		{
			if (count > 0)
			{
				archive.SerializeBytes(value.data(), static_cast<size_t>(count) * sizeof(T));
			}
		}
		else
		{
			for (T& element : value)
			{
				SerializeValue(archive, element);
			}
		}
	}

	template<typename TArchive, typename T>
	void SerializeValue(TArchive& archive, std::optional<T>& value)
	{
		bool hasValue{ value.has_value() };
		SerializeValue(archive, hasValue);

		if constexpr (TArchive::IsLoading)
		{
			if (!hasValue)
			{
				value.reset();
				return;
			}
			if (!value)
			{
				value.emplace();
			}
		}

		if (hasValue)
		{
			SerializeValue(archive, *value);
		}
	}

	//----------------------------------------------------------------------
	// ファイル入出力(ヘッダ: magic + version)
	//----------------------------------------------------------------------

	/** 書き込んだ内容をヘッダ付きでファイルへ保存する。 */
	[[nodiscard]] ZNFILESYSTEM_API bool SaveArchiveToFile(const BinaryWriter& writer, const char8_t* path);

	/**
	* ファイルを全読みしてリーダーを作る。
	* ファイルが存在しない・ヘッダが不正な場合はnullopt。
	*/
	[[nodiscard]] ZNFILESYSTEM_API std::optional<BinaryReader> LoadArchiveFromFile(const char8_t* path);
}

#ifndef ZEN_NVP
#define ZEN_NVP(Value) ::zen::MakeNameValuePair(u8"" #Value, Value)
#endif
