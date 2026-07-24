#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnEditorRuntime/EditorSubsystem.h>

#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	// メッセージ種別の中央 enum は**廃止**: フレームの type スロットは typeKey(ZNSTRUCT 完全修飾名の
	// FNV-1a = ProductTraits<T>::kTypeKey。宣言 = EditorLinkMessages.h が単一真実)。予約キーも無い
	// (ハンドシェイク = TCP 接続そのもの)。配送は EditorMessageDispatcher の登録制 = 中央 switch 無し。

	/**
	* ギズモ操作の段階(TransformChanged の payload 先頭)。C# 側 RuntimeChannel.TransformPhase と一致させる。
	*
	* Begin はドラッグ**開始前**の値を運ぶ。エディタはこれをスナップショットとして持ち、Commit のときに
	* 一度そこへ戻してから確定値を適用する ── そうしないと Undo が「最後の Live 値」までしか戻らない。
	*/
	enum class GizmoTransformPhase : uint8_t
	{
		Begin = 0,  // ドラッグ開始(ドラッグ直前のローカル TRS)
		Live = 1,   // ドラッグ中(間引き。Undo に積まない)
		Commit = 2, // ドラッグ確定(最終ローカル TRS。ここだけ Undo に積む)
	};

	struct EditorRuntimeMessage
	{
		uint32_t typeKey{ 0 }; // ProductTraits<T>::kTypeKey(完全修飾名の FNV-1a)
		std::vector<std::byte> payload{};
	};

	class EditorLinkImpl; // 接続の実体(TCP/スレッド/キュー)。ヘッダに Net 等の依存を漏らさない pimpl。

	/**
	* ランタイム⇔エディタの生 TCP リンク(クライアント側)を担うサブシステム。エディタ(C# RuntimeChannel)が
	* listen し、ランタイム(Zen-Entry.exe)が connect する。1 接続で双方向に流す。
	* フレーム: [int32 LE payloadLen][int32 LE msgType][payload](C# 側 RuntimeChannel と同一)。
	*
	* Initialize で接続し(エディタ未起動なら失敗のまま継続 = ベストエフォート)、ログ転送(structured sink)と
	* GPU キャプチャ通知のフックを張る。Deinitialize はフックを外してから切断・破棄する(dangling コールバック
	* を残さない)。受信メッセージは main thread が TryDequeue で取り出す。
	* 注意: これより前のログ(起動極初期)はエディタへ流れない。早期ログまで拾いたい場合の
	* フック前倒しは合成ルート(Launcher)の責務。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API EditorLinkSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		explicit EditorLinkSubsystem(EditorEngine& editor) noexcept;
		~EditorLinkSubsystem() override;

		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		[[nodiscard]] bool IsConnected() const noexcept;

		/** 受信スレッドが積んだメッセージを main thread 側で取り出す。 */
		[[nodiscard]] bool TryDequeue(EditorRuntimeMessage& outMessage);

		/**
		* 受信メッセージの登録制ディスパッチャ(typeKey → ハンドラ)。受け手のサブシステムが
		* Initialize で自分の扱う型を Register<T> し、ポンプ(SceneSyncSubsystem)が Dispatch する。
		* 中央の switch は存在しない = メッセージ追加は宣言+登録のみで済む。
		*/
		[[nodiscard]] EditorMessageDispatcher& Messages() noexcept { return _messages; }

		/**
		* エディタへトースト通知を1件送る(Notification フレーム)。**任意スレッドから呼べる**。
		* severity は C# 側 ToastSeverity と一致(0=Info,1=Success,2=Warning,3=Error)。
		* linkLabel/linkPath が非空なら、エディタ側でクリック可能なリンク(OS 関連付けアプリで開く)になる。
		* 未接続/キュー溢れ時はドロップ(ベストエフォート)。
		*/
		void SendNotification(uint8_t severity, StringView message, StringView linkLabel, StringView linkPath);

		/**
		* ビューポートクリックのピック結果をエディタへ送る(PickResult フレーム)。ゲームスレッドから呼ぶ。
		* entityId は SceneSync の EntityId(uint64。0 = 何もない場所)。modifiers は bit0=Ctrl, bit1=Shift。
		* エディタ側はこれで選択を更新し、SetSelection で選択セットを送り返す(アウトライン表示)。
		*/
		void SendPickResult(uint64_t entityId, uint8_t modifiers);

		/**
		* ギズモで動かした transform をエディタへ書き戻す(TransformChanged フレーム)。ゲームスレッドから呼ぶ。
		* entityId は **エディタ採番の id**(native EntityId ではない。SceneSyncSubsystem::ToEditorId で変換済み)。
		* 送るのは **ローカル TRS**(エディタの持ち物は local。ワールドはエディタ側で合成される)。
		* 未接続/キュー溢れ時はドロップ(ベストエフォート)。
		*/
		void SendTransformChanged(
			uint64_t entityId,
			GizmoTransformPhase phase,
			const Vector3f& translation,
			const Quaternion& rotation,
			const Vector3f& scale);

		/**
		* エディタのコマンドを起動要求として転送する(EditorCommand フレーム)。ゲームスレッドから呼ぶ。
		* commandId はエディタの ICommandRegistry の id(例: "Undo.Undo")。ビューポートにフォーカスが
		* ある間のグローバルショートカット(Ctrl+Z 等)をエディタへ届けるための経路。
		* 未接続/キュー溢れ時はドロップ(ベストエフォート)。
		*/
		void SendEditorCommand(StringView commandId);

		/**
		* アセットプレビュー窓の準備完了(MeshPreviewReady フレーム)。ゲームスレッドから呼ぶ。
		* hwnd は埋め込み対象の第 2 窓のネイティブハンドル。sessionId はエディタの Open 要求のエコー
		* (エディタ側は自分の現行 sessionId 以外を破棄=ランタイム再起動中の古い窓を掴まない)。
		*/
		void SendMeshPreviewReady(uint64_t sessionId, uint64_t hwnd);

	private:
		std::unique_ptr<EditorLinkImpl> _impl{};
		EditorMessageDispatcher _messages{}; // 受信の登録制配送表(受け手が Register<T> する)
	};
}
