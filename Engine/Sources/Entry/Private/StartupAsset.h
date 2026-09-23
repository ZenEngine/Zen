#pragma once
#include <ZnCore/Misc/AssetTypeId.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h> // StringView(= Utf8StringView)

#include <optional>

namespace zen
{
	/**
	* 起動引数のアセット指定(--level / --experience)を Guid へ解決する。identity は
	*   - Guid 文字列(エディタの表示と同じレイアウト)
	*   - 仮想パス "/Game/..."(source の .znasset のヘッダから Guid を読み、型が expectedType であることを確かめる)
	* のどちらか。解決できなければ option を添えてエラーログを出し nullopt。
	*/
	[[nodiscard]] std::optional<Guid> ResolveStartupAsset(StringView identity, AssetTypeId expectedType, const char8_t* option);
}
