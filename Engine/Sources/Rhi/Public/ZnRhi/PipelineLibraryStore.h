#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen::rhi
{
	/**
	* PSO バイナリの保存先(Docs/Design/PipelineLibrary.md)。
	*
	* デバイスは生成時にここから読み、破棄時に新しく作った PSO を足して書き戻す。中身はバックエンド固有の不透明なバイト列
	* (D3D12 = ID3D12PipelineLibrary の Serialize 結果)で、GPU・ドライバが変わると無効になる(デバイス側が検査して空から作り直す)。
	*
	* ファイル I/O は持たない(RHI はバイト列だけ)。読む・書くのは呼び手(EngineLoop / テストの Main)。
	* 所有も呼び手。デバイスより長生きさせること。world は 1 つのスレッドから触る(デバイスの生成・破棄と同じスレッド)。
	*
	* 世代番号は「同時に生きていた別のデバイスが先に書き戻したか」をデバイスが知るためのもの(書き戻しで更新が消えないように合流する)。
	*/
	class ZNRHI_API PipelineLibraryStore final
	{
	public:
		[[nodiscard]] zen::Span<const std::byte> GetData() const noexcept { return zen::Span<const std::byte>{ _data.GetData(), _data.Num() }; }
		[[nodiscard]] uint64_t GetGeneration() const noexcept { return _generation; }

		/** 中身を置き換える(ファイルから読んだもの / デバイスが書き戻したもの)。世代が進む。 */
		void SetData(TArray<std::byte> data) noexcept
		{
			_data = std::move(data);
			++_generation;
		}

	private:
		TArray<std::byte> _data{};
		uint64_t _generation{ 0 };
	};

	/**
	* プロセス既定の store。DeviceDesc::pipelineLibraryStore が null のデバイスはこれを使う(未登録なら保存も再利用もしない)。
	* テスト exe の Main や EngineLoop が登録する。store を壊す前に nullptr で解除すること。
	*/
	ZNRHI_API void SetDefaultPipelineLibraryStore(PipelineLibraryStore* store) noexcept;
	[[nodiscard]] ZNRHI_API PipelineLibraryStore* GetDefaultPipelineLibraryStore() noexcept;

	/** PipelineLibrary の統計(テスト・ログ用)。 */
	struct PipelineLibraryStats final
	{
		bool enabled{ false };   // このデバイスでライブラリが有効か(store あり・バックエンド対応)
		uint32_t loaded{ 0 };    // ライブラリから当たった PSO の数
		uint32_t stored{ 0 };    // このデバイスで新しく作ってライブラリへ入れた PSO の数
	};
}
