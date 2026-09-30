#pragma once
#include <ZnRenderer/TextureStreamer.h>
#include <ZnAsset/AssetFile.h>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zen
{
	/**
	* ストリーミングの読み込みスレッド(cooked テクスチャの mip ごとの bulk チャンク / メッシュのページの範囲を読む)。
	* 描画側の所有スレッドがディスク待ちで止まらないように専用スレッドで読む。資産ロードのワーカー
	* (ResourceManager)とは独立 = 大きいレベルのロード中でもストリーミングの読み込みが詰まらない。
	*/
	class TextureMipReader final
	{
	public:
		struct Request final
		{
			// 読み出し元(開いたままの CAS blob)。要求が持つ = 読み込みが残る間は、資産の世代や取り出し口が先に破棄されても
			// blob は開いたまま(削除・置換されない)で、その世代の内容を読む。
			std::shared_ptr<AssetChunkSource> source{};
			// 範囲読み(メッシュのページ = ページ本体の中の byte 範囲)。rangeSize == 0 = blob 全体。
			uint64_t rangeOffset{ 0 };
			uint64_t rangeSize{ 0 };
			std::vector<std::byte> bytes{}; // 読み込みスレッドが書き、done の後に所有スレッドが読む
			bool failed{ false };
			std::atomic<bool> done{ false };
			std::atomic<bool> cancelled{ false }; // 読む前に取り消されたら読まない(done は立てる)
		};

		TextureMipReader();
		~TextureMipReader();

		TextureMipReader(const TextureMipReader&) = delete;
		TextureMipReader& operator=(const TextureMipReader&) = delete;

		void Enqueue(std::shared_ptr<Request> request);

	private:
		std::mutex _mutex{};
		std::condition_variable _cv{};
		std::deque<std::shared_ptr<Request>> _queue{};
		bool _stop{ false };
		std::thread _thread{};
	};

	/**
	* cooked テクスチャの mip を TextureMipReader で読む ITextureMipSource。ResTexture の世代が開いた CAS blob
	* (ResTexture::MipSources)を共有で持つ = ResTexture の寿命から独立し、再 cook でパスが書き換わっても、
	* この GPU テクスチャを作った世代の mip だけを読む(世代を混ぜない。VideoMemoryBudget.md §8.2)。
	*/
	class CookedTextureMipSource final : public ITextureMipSource
	{
	public:
		CookedTextureMipSource(std::shared_ptr<TextureMipReader> reader, std::vector<std::shared_ptr<AssetChunkSource>> mipSources,
			std::u8string label);

		[[nodiscard]] MipAcquireResult TryAcquireMip(uint32_t mip, Span<const std::byte>& outData) override;
		void ReleaseMip(uint32_t mip) override;

	private:
		std::shared_ptr<TextureMipReader> _reader{};
		std::vector<std::shared_ptr<AssetChunkSource>> _mipSources{}; // index = mip
		std::u8string _label{}; // ログ用(資産の識別)
		std::vector<std::shared_ptr<TextureMipReader::Request>> _requests{}; // index = mip(null = 未要求)
		std::vector<bool> _failed{};                                         // 読み出しに失敗した mip(以後は要求しない)
	};
}
