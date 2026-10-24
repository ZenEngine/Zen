#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnAsset/ProductBlob.h> // 汎用 Send<TMsg>(ProductBlobBuilder/ProductTraits)

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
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

		/**
		 * エディタからシーン(SceneSync のスナップショット)を受け取る立場か = 編集ビューポートとして起動された
		 * (--purpose=editor、未指定なら --embedded)。ゲーム実行(Standalone 等)は自分でレベルを読むので false
		 * (エディタは編集ビューポートにしかシーンを流さない。Docs/Design/RuntimeTargets.md §8)。
		 */
		[[nodiscard]] bool ReceivesSceneFromEditor() const noexcept;

		/** 受信スレッドが積んだメッセージを main thread 側で取り出す。 */
		[[nodiscard]] bool TryDequeue(EditorRuntimeMessage& outMessage);

		/**
		* 受信メッセージの登録制ディスパッチャ(typeKey → ハンドラ)。受け手のサブシステムが
		* Initialize で自分の扱う型を Register<T> し、ポンプ(SceneSyncSubsystem)が Dispatch する。
		* 中央の switch は存在しない = メッセージ追加は宣言+登録のみで済む。
		*/
		[[nodiscard]] EditorMessageDispatcher& Messages() noexcept { return _messages; }

		/**
		* 型付きメッセージの汎用送信(受信 Register<T> の対)。**メッセージ固有の Send メソッドは
		* もう増やさない** — 組み立ては送り手(機能サブシステム)が自分のファイルで行い、
		* リンクは transport に徹する。root 代入だけのフラットなメッセージ向け。
		* span/string を持つメッセージは fill 版で builder を受け取って組み立てる。
		* 未接続/キュー溢れ時はドロップ(ベストエフォート)。任意スレッド可。
		*/
		template<class TMsg>
		void Send(const TMsg& root)
		{
			ProductBlobBuilder<TMsg> builder{};
			builder.Root() = root;
			EnqueueOutgoing(ProductTraits<TMsg>::kTypeKey, builder.Finish());
		}

		template<class TMsg, class TFill>
		void Send(TFill&& fill)
		{
			ProductBlobBuilder<TMsg> builder{};
			fill(builder);
			EnqueueOutgoing(ProductTraits<TMsg>::kTypeKey, builder.Finish());
		}

		/** 送信キューへ積む(型消去済み。Send<T> の実体)。 */
		void EnqueueOutgoing(uint32_t typeKey, std::vector<std::byte> payload);

		// メッセージ固有の SendXxx は全廃(2026-07-31)— 送信は Send<TMsg> で送り手の機能サブシステムが
		// 自分のファイルで組み立てる(宣言 = EditorLinkMessages.h / 受信 = Messages().Register<T> と対称)。
		// 例外はリンク自身の内部フック(ログ転送・GPU キャプチャ通知)のみ(pimpl 内に閉じる)。


	private:
		std::unique_ptr<EditorLinkImpl> _impl{};
		EditorMessageDispatcher _messages{}; // 受信の登録制配送表(受け手が Register<T> する)
	};
}
