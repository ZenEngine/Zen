#pragma once
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

namespace zen
{
	/**
	* 最小限のバイナリシリアライズ用アーカイブ。
	*
	* UEのFArchiveと同様、読み込みと書き込みを同じ operator<< で双方向に記述する:
	*   ar << health;
	*   ar << name;
	*   ar << inventory;
	* IsLoading()がtrueならファイル→変数、falseなら変数→ファイル。
	*
	* フォーマットは生のリトルエンディアンバイト列。
	* @TODO: バージョニング、エンディアン変換、StructuredArchive(名前付きスロット)。
	*/
	class Archive
	{
	public:
		virtual ~Archive() = default;

		Archive(const Archive&) = delete;
		Archive& operator=(const Archive&) = delete;

		[[nodiscard]] bool IsLoading() const noexcept { return _isLoading; }

		/** 一度エラーになったら以降のSerializeはすべて無視される。読み込み後に必ず確認すること。 */
		[[nodiscard]] bool HasError() const noexcept { return _hasError; }
		void SetError() noexcept { _hasError = true; }

		/** 生バイト列を読む/書く。エラー状態では何もしない。 */
		virtual void Serialize(void* data, uint64_t sizeInBytes) = 0;

	protected:
		explicit Archive(bool isLoading)
			: _isLoading{ isLoading }
		{
		}

	private:
		bool _isLoading;
		bool _hasError{ false };
	};

	//----------------------------------------------------------------------
	// 基本型
	//----------------------------------------------------------------------

	template<typename T>
		requires (std::is_arithmetic_v<T> || std::is_enum_v<T>)
	Archive& operator<<(Archive& archive, T& value)
	{
		archive.Serialize(&value, sizeof(T));
		return archive;
	}

	inline Archive& operator<<(Archive& archive, String& value)
	{
		uint32_t length{ static_cast<uint32_t>(value.size()) };
		archive << length;

		if (archive.IsLoading())
		{
			// 壊れたデータによる巨大確保を防ぐ。
			constexpr uint32_t MaxLength{ 256 * 1024 * 1024 };
			if (length > MaxLength)
			{
				archive.SetError();
				return archive;
			}
			value.resize(length);
		}

		if (length > 0)
		{
			archive.Serialize(value.data(), length);
		}
		return archive;
	}

	template<typename T>
	Archive& operator<<(Archive& archive, std::vector<T>& value)
	{
		uint32_t count{ static_cast<uint32_t>(value.size()) };
		archive << count;

		if (archive.IsLoading())
		{
			constexpr uint32_t MaxCount{ 64 * 1024 * 1024 };
			if (count > MaxCount)
			{
				archive.SetError();
				return archive;
			}
			value.resize(count);
		}

		if constexpr (std::is_trivially_copyable_v<T>)
		{
			if (count > 0)
			{
				archive.Serialize(value.data(), static_cast<uint64_t>(count) * sizeof(T));
			}
		}
		else
		{
			for (T& element : value)
			{
				archive << element;
			}
		}
		return archive;
	}

	//----------------------------------------------------------------------
	// ファイルアーカイブの生成
	//----------------------------------------------------------------------

	/** 読み込み用アーカイブを開く。失敗時はnullptr。 */
	[[nodiscard]] std::unique_ptr<Archive> CreateFileReader(const char8_t* path);

	/** 書き込み用アーカイブを開く(既存ファイルは上書き)。失敗時はnullptr。 */
	[[nodiscard]] std::unique_ptr<Archive> CreateFileWriter(const char8_t* path);
}
