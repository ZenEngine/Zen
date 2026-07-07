#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>

#include <ZnCore/Strings/String.h>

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
		Log = 3,            // ランタイム → エディタのログ転送(C# RuntimeChannel.MessageType.Log と一致)。
		ConsoleCommand = 4, // エディタ → ランタイムのコンソールコマンド実行(payload = UTF-8 のコマンド行)。
		ConsoleCatalog = 5, // ランタイム → エディタのコンソールカタログ(接続時に一度。エディタの補完用)。
		Notification = 6,   // ランタイム → エディタの通知(トースト用。GPUキャプチャ完了など。将来スクショ等も)。
		PickResult = 7,     // ランタイム → エディタのピック結果(ビューポートクリック。entityId + 修飾キー)。
		SetSelection = 8,   // エディタ → ランタイムの選択セット(アウトライン表示対象の entityId 群)。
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

		/**
		* ログ1件をエディタへ転送する(Log フレーム)。**任意スレッドから呼べる**(ログは各スレッドが出す)。
		* 実際の送信は内部の送信スレッドが行い、呼び出し側は待たない(ゲームスレッドを塞がない)。
		* 未接続/キュー溢れ時はドロップ(ベストエフォート)。`category` は null 終端、`message` は長さ指定。
		*/
		virtual void SendLog(uint8_t verbosity, const char8_t* category, const char8_t* message, size_t messageLength) = 0;

		/**
		* エディタへトースト通知を1件送る(Notification フレーム)。**任意スレッドから呼べる**。
		* severity は C# 側 ToastSeverity と一致(0=Info,1=Success,2=Warning,3=Error)。
		* linkLabel/linkPath が非空なら、エディタ側でクリック可能なリンク(OS 関連付けアプリで開く)になる。
		* GPUキャプチャ完了通知などに使う(将来スクリーンショット等にも再利用)。未接続/溢れ時はドロップ。
		*/
		virtual void SendNotification(uint8_t severity, StringView message, StringView linkLabel, StringView linkPath) = 0;

		/**
		* ビューポートクリックのピック結果をエディタへ送る(PickResult フレーム)。ゲームスレッドから呼ぶ。
		* entityId は SceneSync の EntityId(uint64。0 = 何もない場所)。modifiers は bit0=Ctrl, bit1=Shift。
		* エディタ側はこれで選択を更新し、SetSelection で選択セットを送り返す(アウトライン表示)。
		*/
		virtual void SendPickResult(uint64_t entityId, uint8_t modifiers) = 0;
	};

	/** エディタリンクを生成する(合成ルート=Launcher が呼ぶ)。基底型で返し具象を隠す。 */
	[[nodiscard]] ZNEDITORRUNTIME_API std::unique_ptr<IEditorLink> CreateEditorLink();
}
