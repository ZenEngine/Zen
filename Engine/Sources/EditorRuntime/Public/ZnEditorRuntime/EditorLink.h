#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	enum class EditorRuntimeMessageType : int32_t
	{
		Hello = 1,
		SceneSync = 2,
	};

	struct EditorRuntimeMessage
	{
		int32_t type{ 0 };
		std::vector<std::byte> payload{};
	};

	/**
	* ランタイム⇔エディタの生 TCP リンク(クライアント側)。エディタ(C# RuntimeChannel)が listen し、
	* ランタイム(Zen-Entry.exe)が connect する。1 接続で双方向に流す。
	* フレーム: [int32 LE payloadLen][int32 LE msgType][payload](C# 側 RuntimeChannel と同一)。
	* 本文符号化は今は Hello(UTF-8)のみ。将来 reflection 直列化へ寄せる。
	* 具象は隠し、ファクトリ関数で dll-export する(EditorViewportClient と同じ seam)。
	*/
	class IEditorLink
	{
	public:
		virtual ~IEditorLink() = default;

		/** エディタへ接続して Hello を送る。成功時に受信スレッドを起動。失敗してもランタイムは継続(ベストエフォート)。 */
		[[nodiscard]] virtual bool Start(uint16_t port) = 0;

		/** 受信スレッドを止めて接続を閉じる(デストラクタからも呼ばれる)。 */
		virtual void Stop() = 0;

		[[nodiscard]] virtual bool IsConnected() const = 0;

		/** 受信スレッドが積んだメッセージを main thread 側で取り出す。 */
		[[nodiscard]] virtual bool TryDequeue(EditorRuntimeMessage& outMessage) = 0;
	};

	/** エディタリンクを生成する(合成ルート=Launcher が呼ぶ)。基底型で返し具象を隠す。 */
	[[nodiscard]] ZNEDITORRUNTIME_API std::unique_ptr<IEditorLink> CreateEditorLink();
}
