#pragma once
#include <cstdint> // @TODO CoreTypes

namespace zen
{
	class Archive;

	enum class ResourceVersion : int32_t
	{
		InitialVersion = 0,
	};

	struct ResourceFlags
	{
		enum Type : int32_t
		{
			None = 0x00,
		};
	};

	struct ResourceHeader final
	{
		int32_t magic{};
		/** このヘッダーのバージョン */
		int32_t fileVersion{};
		/** Resourceの設定フラグ */
		int32_t resourceFlags{};
		/** 自分のパッケージが外に出す（公開する）数 */
		int32_t numExportedObjects{};
		/** 他のパッケージをハード参照する数 */
		int32_t numHardReferences{};
		/** 他のパッケージをソフト参照する数 */
		int32_t numSoftReferences{};
		/** データ部のデータ開始位置オフセット */
		int64_t payloadDataStartOffset{};

		void Serialize()
		{
			// magicが正しいかどうか。
		}
	};
}