#pragma once
#include <ZnCore/Misc/Guid.h>
#include <string>
#include <unordered_map>

namespace zen
{
	/**
	* Guid → アセットファイル絶対パスの対応表(カタログ)。**ロードはしない**純データで、
	* ResourceManager の Guid 解決(LoadByGuid)がここを引く。
	*
	* 供給元は現状エディタの SceneSync `RegisterAssetPath` push のみ(ResourceManager::RegisterGuidPath
	* 経由)。スタンドアロン実行を作るときは cook manifest / ディレクトリ規約を同じ `Register` へ
	* 流し込む(supply の差し替え点はここ)。型情報(assetTypeId)が wire に載るようになったら
	* エントリへ持たせる(現状はロード時に header から得るため保持しない)。
	*/
	class AssetCatalog final
	{
	public:
		/** 対応を登録する(後着優先=エディタの再送で更新)。無効 guid / 空パスは無視。 */
		void Register(const Guid& guid, std::u8string absolutePath)
		{
			if (guid.IsValid() && !absolutePath.empty())
			{
				_paths[guid] = std::move(absolutePath);
			}
		}

		/** guid の登録パスを返す(未登録は nullptr)。 */
		[[nodiscard]] const std::u8string* FindPath(const Guid& guid) const
		{
			const auto it{ _paths.find(guid) };
			return it != _paths.end() ? &it->second : nullptr;
		}

	private:
		std::unordered_map<Guid, std::u8string> _paths{};
	};
}
