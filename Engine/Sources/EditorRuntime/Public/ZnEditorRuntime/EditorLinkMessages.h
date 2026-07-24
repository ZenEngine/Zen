#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー
#include <cstdint>

/**
* エディタ⇔ランタイム IPC のメッセージペイロード宣言(型付きプロトコル)。
*
* フレーミング([i32 len][i32 type][payload])は従来どおりで、payload が ZPRB blob になる。
* この宣言が**両言語のレイアウトの単一真実**: HeaderTool が offset/バージョンハッシュを計算し、
*  - CsWriter(エディタ → ランタイム便): C# 側に型付き Writer を生成(ZenEditor.Ipc)。C++ は
*    ProductBlobView + ProductTraits<T> で読む。
*  - CsReader(ランタイム → エディタ便): C# 側に型付き Reader を生成(ZenEditor.Ipc)。C++ は
*    ProductBlobBuilder<T> で書く。
* バージョンハッシュ不一致(片側だけ再ビルド等)は受信側の Open 失敗 = メッセージ破棄+ログで、
* 手書き enum/レイアウトの目視一致に依存しない。
*
* ここに無いもの(意図的に非 ZPRB):
*  - Hello: 素の UTF-8 文字列(接続ハンドシェイク。プロトコル形式そのものの前提にしない)
*  - SceneSync: op ストリーム(専用 applier。メッセージ struct の粒度ではない)
*/
namespace zen
{
	// フレームの type スロットは常に ProductTraits<T>::kTypeKey(完全修飾名の FNV-1a)。
	// 予約キーは無い — 全メッセージがこのヘッダの ZNSTRUCT 宣言(旧 Hello ハンドシェイクは削除。
	// 接続確立 = TCP accept そのもの。旧 SceneSync ストリームは下の Scene*Msg 群へ統合済み)。

	//--- エディタ → ランタイム(C# が書く=CsWriter) ---

	/** コンソールコマンド実行(Output Log の入力欄)。結果はログ転送で戻る。 */
	ZNSTRUCT(Product, CsWriter)
	struct ConsoleCommandMsg final
	{
		ZNPROPERTY(Field = 1) ProductStringRef commandLine{};
	};

	/** 選択セット(アウトライン表示対象)。空 = 選択解除。 */
	ZNSTRUCT(Product, CsWriter)
	struct SetSelectionMsg final
	{
		ZNPROPERTY(Field = 1) ProductSpan<uint64_t> entityIds{};
	};

	/** アセットプレビュー窓を開く。sessionId=窓 ID、requestId=単調増加(古いロード完了の破棄鍵)。 */
	ZNSTRUCT(Product, CsWriter)
	struct OpenMeshPreviewMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 3) Guid assetGuid{};
	};

	/** アセットプレビュー窓を閉じる(ランタイムは窓をプールへ返す)。 */
	ZNSTRUCT(Product, CsWriter)
	struct CloseMeshPreviewMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
	};

	/**
	* コリジョン表示オーバーライド(Generate/Clear 直後の未保存データの即時表示)。
	* レイアウトは凸包生成 API と同じ(ハル順連結 float3 + ハルごとの点数/インデックス数。
	* index はハルローカル)。全 span 空 = 「コリジョン無し」の表示(Clear)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct MeshPreviewCollisionMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) ProductSpan<uint32_t> hullPointCounts{};
		ZNPROPERTY(Field = 3) ProductSpan<uint32_t> hullIndexCounts{};
		ZNPROPERTY(Field = 4) ProductSpan<float> pointsXyz{};
		ZNPROPERTY(Field = 5) ProductSpan<uint32_t> indices{};
	};

	//--- シーン同期(エディタ → ランタイム。旧 SceneSync ストリームの op 群を型付きメッセージへ統合)---
	// 1 op = 1 メッセージ(順序は TCP+受信 SPSC キューが保証)。エディタ側 ChangeStamp は wire に
	// 載せない(ランタイムは従来から読み飛ばしており、エコーバックも存在しない=編集側の帳簿)。
	// EntityId はエディタ採番(越境キー)。applier(SceneSyncWorldApplier)が native へ写像する。

	/** レベルロード開始(スナップショット先頭)。ランタイムは World を空にして受け入れ準備する。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneBeginLoadMsg final
	{
		ZNPROPERTY(Field = 1) Guid level{};
	};

	/** レベルロード終了(スナップショット末尾)。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneEndLoadMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t reserved{ 0 }; // 空メッセージ(ZPRB は空 root 不可)
	};

	/** エンティティ生成。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneSpawnMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t parentId{ 0 }; // 0 = ルート
		ZNPROPERTY(Field = 3) int32_t index{ 0 };     // 兄弟内の挿入位置
		ZNPROPERTY(Field = 4) ProductStringRef name{};
	};

	/** エンティティ破棄(サブツリーごと)。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneDestroyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
	};

	/** エンティティ改名。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneRenameMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef name{};
	};

	/** 親付け替え。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneReparentMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t parentId{ 0 }; // 0 = ルート
		ZNPROPERTY(Field = 3) int32_t index{ 0 };
	};

	/** コンポーネント付与/更新(upsert)。fields = ZTFS v2 full doc のバイト列。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneAttachComponentMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef componentTypeName{};
		ZNPROPERTY(Field = 3) ProductSpan<uint8_t> fields{};
	};

	/** コンポーネント除去。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneDetachComponentMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef componentTypeName{};
	};

	/** アセットパス登録(Guid → cooked 絶対パス。ホットリロード/後着依存の再解決も担う)。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneRegisterAssetPathMsg final
	{
		ZNPROPERTY(Field = 1) Guid asset{};
		ZNPROPERTY(Field = 2) ProductStringRef absolutePath{};
	};

	//--- ランタイム → エディタ(C# が読む=CsReader) ---

	/** ログ転送(Output Log)。level = zen::LogLevel(Trace=0..Fatal=5)。 */
	ZNSTRUCT(Product, CsReader)
	struct LogMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t level{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef category{};
		ZNPROPERTY(Field = 3) ProductStringRef message{};
	};

	/**
	* コンソールカタログの 1 エントリ(接続時に一度・補完用)。
	* kind: 0=コマンド 1=CVar。valueType: CVar のとき zen::CVarType(0=Int,1=Float,2=Bool,3=String)、
	* コマンドは 0xFF。value: CVar の現在値(コマンドは空)。
	*/
	ZNSTRUCT(Product)
	struct ConsoleCatalogEntry final
	{
		ZNPROPERTY(Field = 1) uint8_t kind{ 0 };
		ZNPROPERTY(Field = 2) uint8_t valueType{ 0xFF };
		ZNPROPERTY(Field = 3) ProductStringRef name{};
		ZNPROPERTY(Field = 4) ProductStringRef help{};
		ZNPROPERTY(Field = 5) ProductStringRef value{};
	};

	ZNSTRUCT(Product, CsReader)
	struct ConsoleCatalogMsg final
	{
		ZNPROPERTY(Field = 1) ProductSpan<ConsoleCatalogEntry> entries{};
	};

	/** トースト通知。severity: 0=Info 1=Success 2=Warning 3=Error。linkPath 非空 = クリック可能リンク。 */
	ZNSTRUCT(Product, CsReader)
	struct NotificationMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t severity{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef message{};
		ZNPROPERTY(Field = 3) ProductStringRef linkLabel{};
		ZNPROPERTY(Field = 4) ProductStringRef linkPath{};
	};

	/** ビューポートクリックのピック結果。entityId=0 は空クリック。modifiers: bit0=Ctrl bit1=Shift。 */
	ZNSTRUCT(Product, CsReader)
	struct PickResultMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t modifiers{ 0 };
	};

	/** ギズモ書き戻し(ローカル TRS)。phase = GizmoTransformPhase(Begin=0/Live=1/Commit=2)。 */
	ZNSTRUCT(Product, CsReader)
	struct TransformChangedMsg final
	{
		ZNPROPERTY(Field = 1)  uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2)  uint8_t phase{ 0 };
		ZNPROPERTY(Field = 3)  float tx{ 0.0f };
		ZNPROPERTY(Field = 4)  float ty{ 0.0f };
		ZNPROPERTY(Field = 5)  float tz{ 0.0f };
		ZNPROPERTY(Field = 6)  float qx{ 0.0f };
		ZNPROPERTY(Field = 7)  float qy{ 0.0f };
		ZNPROPERTY(Field = 8)  float qz{ 0.0f };
		ZNPROPERTY(Field = 9)  float qw{ 1.0f };
		ZNPROPERTY(Field = 10) float sx{ 1.0f };
		ZNPROPERTY(Field = 11) float sy{ 1.0f };
		ZNPROPERTY(Field = 12) float sz{ 1.0f };
	};

	/** ランタイム → エディタのコマンド転送(Ctrl+Z 等のフォーカス外コマンド)。 */
	ZNSTRUCT(Product, CsReader)
	struct EditorCommandMsg final
	{
		ZNPROPERTY(Field = 1) ProductStringRef commandId{};
	};

	/** プレビュー窓の埋め込み準備完了(第 2 窓の HWND)。 */
	ZNSTRUCT(Product, CsReader)
	struct MeshPreviewReadyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t hwnd{ 0 };
	};
}
