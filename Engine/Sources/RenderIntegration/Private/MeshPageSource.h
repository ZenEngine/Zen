#pragma once
#include "TextureMipReader.h"
#include <ZnRenderer/MeshStreamer.h>
#include <ZnAsset/AssetFile.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	/**
	* cooked のページ化メッシュのページ本体(1 本の CAS blob)を範囲で読む IMeshPageSource(Docs/Design/MeshStreaming.md §6.5)。
	* 読み込みはストリーミングの読み込みスレッド(TextureMipReader)で行う。blob は ResStaticMesh の世代が開いたもの(共有)=
	* 再 cook でパスが書き換わっても、この GPU 実体を作った世代のページだけを読む(世代を混ぜない)。
	*/
	class CookedMeshPageSource final : public IMeshPageSource
	{
	public:
		CookedMeshPageSource(std::shared_ptr<TextureMipReader> reader, std::shared_ptr<AssetChunkSource> pages, std::u8string label);
		~CookedMeshPageSource() override;

		void Request(uint32_t page, uint64_t offsetBytes, uint32_t sizeBytes) override;
		[[nodiscard]] Poll TryTake(uint32_t page, std::vector<std::byte>& out) override;
		void Cancel(uint32_t page) override;

	private:
		std::shared_ptr<TextureMipReader> _reader{};
		std::shared_ptr<AssetChunkSource> _pages{};
		std::u8string _label{};
		std::unordered_map<uint32_t, std::shared_ptr<TextureMipReader::Request>> _requests{};
	};
}
