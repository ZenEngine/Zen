#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー
#include <cstdint>

/**
* エディタ⇔ランタイム IPC のメッセージペイロード宣言(型付きプロトコル)。
*
* フレーミング([i32 len][i32 type][payload])は従来どおりで、payload が ZPRB blob になる。
* この宣言が**両言語のレイアウトの単一真実**: HeaderTool が offset/バージョンハッシュを計算し、
*  - CsWriter(エディタ → ランタイム便): C# 側に型付き Writer を生成(ZenEditor.Ipc)。C++ は
*    ProductView<T> で読む。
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

	/**
	* コンソールコマンド実行(Output Log の入力欄 / console.exec)。結果はログ転送で戻るほか、
	* requestId != 0 なら ConsoleCommandResultMsg で同じ id を返す(Operations の要求/応答相関)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct ConsoleCommandMsg final
	{
		ZNPROPERTY(Field = 1) ProductStringRef commandLine{};
		ZNPROPERTY(Field = 2) uint64_t requestId{ 0 };
	};

	/**
	* viewport のスクリーンショット要求(viewport.screenshot)。sessionId=0 はメインビューポート。
	* ランタイム側で max 以内へダウンスケールし PNG にして ViewportCaptureReadyMsg で返す。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct CaptureViewportMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 3) uint32_t maxWidth{ 1920 };
		ZNPROPERTY(Field = 4) uint32_t maxHeight{ 1080 };
	};

	/** 選択セット(アウトライン表示対象)。空 = 選択解除。 */
	ZNSTRUCT(Product, CsWriter)
	struct SetSelectionMsg final
	{
		ZNPROPERTY(Field = 1) ProductSpan<uint64_t> entityIds{};
	};

	/**
	* アセットプレビュー窓を開く。sessionId=窓 ID、requestId=単調増加(古いロード完了の破棄鍵)。
	* assetType はアセット型の fourCC(0 = StaticMesh 既定。'PRFB' = Prefab をインスタンス化して表示)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct OpenMeshPreviewMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 3) Guid assetGuid{};
		ZNPROPERTY(Field = 4) uint32_t assetType{ 0 };
	};

	/** アセットプレビュー窓を閉じる(ランタイムは窓をプールへ返す)。 */
	ZNSTRUCT(Product, CsWriter)
	struct CloseMeshPreviewMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
	};

	/**
	* アセットのサムネイル描画要求(窓なし PreviewScene で 1 枚描いて readback)。
	* assetType はアセット型の fourCC('HSTM'=StaticMesh / 'PRFB'=Prefab / 'MATL'=Material)。
	* 結果は AssetThumbnailReadyMsg(失敗=タイムアウト等は返信なし。エディタ側は要求を上書き可)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct RenderAssetThumbnailMsg final
	{
		ZNPROPERTY(Field = 1) Guid assetGuid{};
		ZNPROPERTY(Field = 2) uint32_t assetType{ 0 };
		ZNPROPERTY(Field = 3) uint32_t size{ 256 }; // 正方形出力の辺(px)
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

	//--- アニメーションプレビュー(Skeleton 'SKEL' / AnimClip 'ANIM' ビューア)---
	// 窓の開閉は OpenMeshPreviewMsg/CloseMeshPreviewMsg の既存経路(プール/Ready 通知)に乗せ、
	// 表示対象と再生状態はここで**宣言的に全量**送る(Play/Pause/Seek の個別コマンドにしない=
	// 再接続・遅延到着時にエディタが同じメッセージを再送するだけで復元できる)。

	/**
	* エディタ → ランタイム: アニメプレビューの表示対象。clipGuid 無効 = Skeleton ビューア(bind pose)。
	* AnimClip product は skeleton 参照を持たない(pathHash 疎結合)ため、skeleton の解決は
	* エディタの責務(ImportGroupIndex / 明示選択)— wire は解決済みの組を運ぶだけ。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SetAnimPreviewContextMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 3) Guid skeletonGuid{};
		ZNPROPERTY(Field = 4) Guid clipGuid{};
		/** プレビューに重ねる SkinnedMesh(ImportGroupIndex の同一 FBX 由来候補)。無効 = ボーンのみ。 */
		ZNPROPERTY(Field = 5) Guid skinnedMeshGuid{};
	};

	/**
	* エディタ → ランタイム: アニメプレビューの再生状態(宣言的全量)。
	* time は seekSeq が前回適用値と異なるときだけ適用(スクラブ)— 再生中の時刻の権威はランタイム
	* (AnimPreviewTimeMsg)で、エディタの状態送信が再生位置を巻き戻さない。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SetAnimPreviewStateMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t playing{ 0 };
		ZNPROPERTY(Field = 3) uint8_t loop{ 1 };
		ZNPROPERTY(Field = 4) uint16_t _reserved{ 0 }; // 4B 整列(パディング決定性)
		ZNPROPERTY(Field = 5) float rate{ 1.0f };
		ZNPROPERTY(Field = 6) float time{ 0.0f };
		ZNPROPERTY(Field = 7) uint32_t seekSeq{ 0 };   // 単調増加。0 = シーク要求なし
		ZNPROPERTY(Field = 8) uint64_t selectedJointPathHash{ 0 }; // 0 = 選択なし(ハイライト)
	};

	/** アニメプレビュー document の joint 1 個(bind local TRS 付きフラット)。 */
	ZNSTRUCT(Product)
	struct AnimPreviewJoint final
	{
		ZNPROPERTY(Field = 1)  uint64_t pathHash{ 0 };
		ZNPROPERTY(Field = 2)  int32_t parentIndex{ -1 }; // -1 = ルート
		ZNPROPERTY(Field = 3)  uint32_t _reserved{ 0 };   // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 4)  float translationX{ 0.0f };
		ZNPROPERTY(Field = 5)  float translationY{ 0.0f };
		ZNPROPERTY(Field = 6)  float translationZ{ 0.0f };
		ZNPROPERTY(Field = 7)  float rotationX{ 0.0f };
		ZNPROPERTY(Field = 8)  float rotationY{ 0.0f };
		ZNPROPERTY(Field = 9)  float rotationZ{ 0.0f };
		ZNPROPERTY(Field = 10) float rotationW{ 1.0f };
		ZNPROPERTY(Field = 11) float scaleX{ 1.0f };
		ZNPROPERTY(Field = 12) float scaleY{ 1.0f };
		ZNPROPERTY(Field = 13) float scaleZ{ 1.0f };
	};

	/** アニメプレビュー document の ClipMarker 1 個(名前はランタイムに無い=hash のみ)。 */
	ZNSTRUCT(Product)
	struct AnimPreviewMarker final
	{
		ZNPROPERTY(Field = 1) uint64_t markerHash{ 0 };
		ZNPROPERTY(Field = 2) float time{ 0.0f };      // クリップ秒
		ZNPROPERTY(Field = 3) uint32_t _reserved{ 0 }; // 8B 整列(パディング決定性)
	};

	/**
	* ランタイム → エディタ: アニメプレビューのロード済み document 情報(joint 木・bind TRS・クリップ情報・
	* 結合診断)。C# 側の Skeleton/AnimClip アセットは Name しか持たないため、UI の表示素材はこれが運ぶ。
	* trackCount/matchedTrackCount/missingTrackHashes = pathHash 結合の診断(何本結合でき何本欠けたか)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct AnimPreviewDocumentMsg final
	{
		ZNPROPERTY(Field = 1)  uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2)  uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 3)  Guid skeletonGuid{};
		ZNPROPERTY(Field = 4)  Guid clipGuid{};
		ZNPROPERTY(Field = 5)  ProductSpan<AnimPreviewJoint> joints{};
		ZNPROPERTY(Field = 6)  ProductStringRef jointNames{}; // '\n' 連結 UTF-8(joints と同順)
		ZNPROPERTY(Field = 7)  float duration{ 0.0f };
		ZNPROPERTY(Field = 8)  float frameRate{ 0.0f };
		ZNPROPERTY(Field = 9)  uint32_t frameCount{ 0 };
		ZNPROPERTY(Field = 10) uint32_t trackCount{ 0 };        // クリップのトラック総数
		ZNPROPERTY(Field = 11) uint32_t matchedTrackCount{ 0 }; // skeleton へ結合できた数
		ZNPROPERTY(Field = 12) uint8_t hasClip{ 0 };
		ZNPROPERTY(Field = 13) uint8_t hasRootMotion{ 0 };
		ZNPROPERTY(Field = 14) uint16_t _reserved{ 0 };         // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 15) ProductSpan<uint64_t> missingTrackHashes{}; // 結合できなかったトラック
		ZNPROPERTY(Field = 16) ProductSpan<AnimPreviewMarker> markers{};   // time 昇順
	};

	/** ランタイム → エディタ: 再生時刻(権威=ランタイム。前進/末端停止/シーク適用時に送る)。 */
	ZNSTRUCT(Product, CsReader)
	struct AnimPreviewTimeMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) float time{ 0.0f };
		ZNPROPERTY(Field = 3) uint8_t playing{ 0 };
	};

	/**
	* ランタイム → エディタ: ビューポートクリックのボーン選択(CPU レイヒットテスト)。
	* jointPathHash=0 は空クリック=選択解除。エディタはツリー選択へ反映し、状態全量
	* (selectedJointPathHash 込み)のエコーバックがランタイムのハイライトを確定する。
	*/
	ZNSTRUCT(Product, CsReader)
	struct AnimPreviewJointPickedMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t jointPathHash{ 0 };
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
		ZNPROPERTY(Field = 5) uint8_t visible{ 1 };   // 永続の可視フラグ(初期状態。非表示 entity が 1 フレーム描かれるのを防ぐ)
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

	/**
	* 可視性(Docs/Design/EntityVisibility.md)。2 ビットを 1 op で送り順序問題を無くす。
	* visible = 永続(Details の Visible)/ editorHidden = 一時(Outliner の目アイコン。エディタ World のみ)。
	* 階層合成はランタイム(World)が行う=子の状態は送らない。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SceneSetVisibilityMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t visible{ 1 };
		ZNPROPERTY(Field = 3) uint8_t editorHidden{ 0 };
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

	//--- ギズモ共有状態(双方向 LWW 同期。blob の書き手は一方の言語だけ=方向別 2 メッセージ) ---
	// mode: 0=Translate 1=Rotate 2=Scale 3=Select / space: 0=World 1=Local。
	// 両側がローカルで即時変更でき(エディタ=メニュー/ツールバー、ランタイム=Q/W/E/R/X キー)、
	// 変更した側が全量を送る。エコーは両側の「最後に送受した値」比較で止まる
	// (エディタ=ViewportService / ランタイム=SceneSyncSubsystem watcher)。
	// 永続はエディタ(EditorGeneralConfig)が担い、接続時にエディタが初期状態を送る。

	/** エディタ → ランタイム: ギズモ状態の適用要求。 */
	ZNSTRUCT(Product, CsWriter)
	struct SetGizmoStateMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t mode{ 0 };
		ZNPROPERTY(Field = 2) uint8_t space{ 0 };
	};

	/** ランタイム → エディタ: ギズモ状態のローカル変更通知(W/E/R/X キー・コンソール)。 */
	ZNSTRUCT(Product, CsReader)
	struct GizmoStateChangedMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t mode{ 0 };
		ZNPROPERTY(Field = 2) uint8_t space{ 0 };
	};

	//--- ランタイム → エディタ(C# が読む=CsReader) ---

	/** ConsoleCommandMsg(requestId != 0)への応答。text は ConsoleRegistry::Execute の表示文字列。 */
	ZNSTRUCT(Product, CsReader)
	struct ConsoleCommandResultMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t ok{ 1 };
		ZNPROPERTY(Field = 3) ProductStringRef text{};
	};

	/** CaptureViewportMsg への応答(PNG バイト列。ok=0 なら error に理由)。 */
	ZNSTRUCT(Product, CsReader)
	struct ViewportCaptureReadyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t ok{ 0 };
		ZNPROPERTY(Field = 3) uint32_t width{ 0 };
		ZNPROPERTY(Field = 4) uint32_t height{ 0 };
		ZNPROPERTY(Field = 5) ProductSpan<uint8_t> png{};
		ZNPROPERTY(Field = 6) ProductStringRef error{};
	};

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

	/** 配置プレビュー開始(コンテンツブラウザからのドラッグがビューポートへ入った)。
	 * ランタイムはゴースト(プレビュー用エンティティ)を生成する。assetType = fourCC('HSTM' 等)。 */
	ZNSTRUCT(Product, CsWriter)
	struct PlacementPreviewBeginMsg final
	{
		ZNPROPERTY(Field = 1) Guid assetGuid{};
		ZNPROPERTY(Field = 2) uint32_t assetType{ 0 };
	};

	/** 配置プレビュー移動(ビューポート正規化 UV [0,1]。原点=左上)。 */
	ZNSTRUCT(Product, CsWriter)
	struct PlacementPreviewMoveMsg final
	{
		ZNPROPERTY(Field = 1) float u{ 0.0f };
		ZNPROPERTY(Field = 2) float v{ 0.0f };
	};

	/** 配置プレビュー終了(ドロップ成立/キャンセル問わず)。ゴーストを破棄する。 */
	ZNSTRUCT(Product, CsWriter)
	struct PlacementPreviewEndMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t reserved{ 0 }; // 空メッセージ(ZPRB は空 root 不可)
	};

	/** ランタイム → エディタ: 配置プレビューの現在交点(ワールド translation)。
	 * valid=0 はレイ不成立(空を向いている等)= ドロップ時は既定位置に落とす。 */
	ZNSTRUCT(Product, CsReader)
	struct PlacementPreviewTransformMsg final
	{
		ZNPROPERTY(Field = 1) Vector3f translation{ 0.0f, 0.0f, 0.0f };
		ZNPROPERTY(Field = 2) uint8_t valid{ 0 };
	};

	/** ギズモ書き戻し(ローカル TRS)。phase = GizmoTransformPhase(Begin=0/Live=1/Commit=2)。 */
	ZNSTRUCT(Product, CsReader)
	struct TransformChangedMsg final
	{
		ZNPROPERTY(Field = 1)  uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2)  uint8_t phase{ 0 };
		ZNPROPERTY(Field = 3)  Vector3f translation{ 0.0f, 0.0f, 0.0f };
		ZNPROPERTY(Field = 4)  float qx{ 0.0f };
		ZNPROPERTY(Field = 5)  float qy{ 0.0f };
		ZNPROPERTY(Field = 6)  float qz{ 0.0f };
		ZNPROPERTY(Field = 7)  float qw{ 1.0f };
		ZNPROPERTY(Field = 8)  Vector3f scale{ 1.0f, 1.0f, 1.0f };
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

	//--- シーンビューポートペイン(エディタ側スプリッタ分割の追加ペイン。1 ペイン = 1 埋め込み窓)---
	// アセットプレビュー窓と同じ「エディタ採番 sessionId+窓プール+Ready で HWND 通知」のパターン。
	// 表示対象は Active World のシーン(カメラは各ペイン独立)。設定は宣言的全量(再送=復元)。

	/** エディタ → ランタイム: シーンペイン窓を開く(既存 sessionId は再表示)。 */
	ZNSTRUCT(Product, CsWriter)
	struct OpenSceneViewportMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
	};

	/** エディタ → ランタイム: シーンペイン窓を閉じる(ランタイムは窓をプールへ返す)。 */
	ZNSTRUCT(Product, CsWriter)
	struct CloseSceneViewportMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
	};

	/**
	* エディタ → ランタイム: シーンペインの per-view 設定(宣言的全量)。ペインのツールバーが
	* 変更のたび全量を送る(Ready 後の初期 push も同じメッセージ=復元経路が 1 本)。
	* viewMode の値域はメインビューポートの viewport.viewmode と同じ(C++ ViewMode)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SetSceneViewportSettingsMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t viewMode{ 0 };
		ZNPROPERTY(Field = 3) uint8_t showGrid{ 1 };
		ZNPROPERTY(Field = 4) uint8_t showEditorIcons{ 0 };
		ZNPROPERTY(Field = 5) uint8_t showViewAxes{ 1 };
		/**
		* 軸固定ビュー(DCC の正射影ビュー)。0 = 自由透視、1..6 = Top/Bottom/Front/Back/Left/Right。
		* 非 0 でカメラは軸向きの正射影に固定(回転無効=パン+ズームのみ)。ズーム量はランタイム側の状態。
		*/
		ZNPROPERTY(Field = 6) uint8_t axisView{ 0 };
		ZNPROPERTY(Field = 7) uint8_t _reserved0{ 0 }; // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 8) uint16_t _reserved1{ 0 };
	};

	/** ランタイム → エディタ: シーンペイン窓の埋め込み準備完了(HWND)。 */
	ZNSTRUCT(Product, CsReader)
	struct SceneViewportReadyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t hwnd{ 0 };
	};

	/**
	* サムネイル描画の結果(RenderAssetThumbnailMsg への返信)。rgba は width×height の RGBA8
	* (行パディングなし・上から下)。JPEG 化と .znasset(Thumbnail セクション)への保存はエディタの責務。
	*/
	ZNSTRUCT(Product, CsReader)
	struct AssetThumbnailReadyMsg final
	{
		ZNPROPERTY(Field = 1) Guid assetGuid{};
		ZNPROPERTY(Field = 2) uint32_t width{ 0 };
		ZNPROPERTY(Field = 3) uint32_t height{ 0 };
		ZNPROPERTY(Field = 4) ProductSpan<uint8_t> rgba{};
	};
}
