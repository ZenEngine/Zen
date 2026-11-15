#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <cstdint>

namespace zen
{
	/**
	* 切り分け用: 1 フレームぶんの全パスの定数(b2 = UploadPassConstants)と view 定数(b1)を書き出す。
	* `r.Debug.DumpPassConstants`(コマンド)で次の描画フレームを 1 回だけ取り込み、フレームの終わりにログへ
	* 「パス名 | 種別 | バイト数 | ハッシュ | 16 進」の 1 行ずつで出す(撮影の決定性の切り分け。MeshletCookQuality.md §79.3)。
	* 取り込んでいないときは原子変数を 1 回読むだけ。
	*/
	namespace PassConstantsCapture
	{
		/** 今フレームを取り込み中か(どのスレッドから読んでもよい)。 */
		[[nodiscard]] ZNRENDERCORE_API bool IsActive() noexcept;
		/** 定数 1 件を記録する(取り込み中だけ。どのスレッドからでもよい)。パス名は SetCurrentPass で立てたもの。 */
		ZNRENDERCORE_API void Record(const char8_t* kind, const void* data, uint64_t sizeInBytes);
		/** 今のスレッドで記録しているパスの名前(RenderGraph::ExecutePass が立てる。nullptr = パスの外)。 */
		ZNRENDERCORE_API void SetCurrentPass(const char8_t* passName) noexcept;
		/** 描画フレームの始まり(RenderSystem::BeginRenderFrame)。CVar が立っていれば取り込みを始め、CVar を 0 に戻す。 */
		ZNRENDERCORE_API void BeginFrame();
		/** 描画フレームの終わり(RenderSystem::EndRenderFrame)。取り込んだものをログへ出して止める。 */
		ZNRENDERCORE_API void EndFrame();

		/** パスの記録の間だけパス名を立てる(RenderGraph::ExecutePass)。 */
		class CurrentPassScope final
		{
		public:
			explicit CurrentPassScope(const char8_t* passName) noexcept { SetCurrentPass(passName); }
			~CurrentPassScope() { SetCurrentPass(nullptr); }
			CurrentPassScope(const CurrentPassScope&) = delete;
			CurrentPassScope& operator=(const CurrentPassScope&) = delete;
		};
	}
}
