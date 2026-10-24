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
		/** sessionId の番号体系: 0 = シーンのビューポート(0 = メイン / それ以外 = シーンペイン)、1 = アセットプレビュー窓。 */
		ZNPROPERTY(Field = 5) uint32_t source{ 0 };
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
		// AnimClip('ANIM')専用。cooked クリップは骨格参照を持たないため、エディタが
		// AnimClipAsset.Skeleton / SkeletonAsset.PreviewMesh から解決して同梱する。
		// skinnedMeshGuid 無効 = ボーン表示のみ。撮る時刻は 0(ビューア初期ポーズと同じ)。
		ZNPROPERTY(Field = 4) Guid skeletonGuid{};
		ZNPROPERTY(Field = 5) Guid skinnedMeshGuid{};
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

	/**
	* ランタイム → エディタ: 再生時刻(権威=ランタイム。前進/末端停止/シーク適用/選択 joint 変化時に送る)。
	* 選択 joint の評価済みポーズ(local=親空間 / model=骨格ルート空間。scale は uniform)を同便で返す。
	* selectedJointPathHash=0 はポーズ無し(未選択 or 未解決)。エディタの詳細パネルがリアルタイム表示する。
	*/
	ZNSTRUCT(Product, CsReader)
	struct AnimPreviewTimeMsg final
	{
		ZNPROPERTY(Field = 1)  uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2)  float time{ 0.0f };
		ZNPROPERTY(Field = 3)  uint8_t playing{ 0 };
		ZNPROPERTY(Field = 4)  uint64_t selectedJointPathHash{ 0 };
		ZNPROPERTY(Field = 5)  float localTranslationX{ 0.0f };
		ZNPROPERTY(Field = 6)  float localTranslationY{ 0.0f };
		ZNPROPERTY(Field = 7)  float localTranslationZ{ 0.0f };
		ZNPROPERTY(Field = 8)  float localRotationX{ 0.0f };
		ZNPROPERTY(Field = 9)  float localRotationY{ 0.0f };
		ZNPROPERTY(Field = 10) float localRotationZ{ 0.0f };
		ZNPROPERTY(Field = 11) float localRotationW{ 1.0f };
		ZNPROPERTY(Field = 12) float localScale{ 1.0f };
		ZNPROPERTY(Field = 13) float modelTranslationX{ 0.0f };
		ZNPROPERTY(Field = 14) float modelTranslationY{ 0.0f };
		ZNPROPERTY(Field = 15) float modelTranslationZ{ 0.0f };
		ZNPROPERTY(Field = 16) float modelRotationX{ 0.0f };
		ZNPROPERTY(Field = 17) float modelRotationY{ 0.0f };
		ZNPROPERTY(Field = 18) float modelRotationZ{ 0.0f };
		ZNPROPERTY(Field = 19) float modelRotationW{ 1.0f };
		ZNPROPERTY(Field = 20) float modelScale{ 1.0f };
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

	/**
	* エディタ → ランタイム: Effect プレビューの状態(宣言的全量。EffectSystem.md §6)。
	* restartSeq が前回適用値と異なれば最初から流し直す。loop = 粒が全部消えて 1 秒たったら流し直す
	* (一度きりの burst を見続けるため)。floor = 足元(y=0)に床を置く(深度衝突・ソフトフェードの確認用)。
	* move = 発生源を半径 1.5m の円で動かす(移動距離で生む spawner・速度の継承・煙の尾の確認用)。
	* paused = シミュレーションを止める(描画は最後の状態のまま。属性スプレッドシートで粒を止めて見る)。
	* snapshotSeq が前回適用値と異なれば粒を読み戻して EffectPreviewSnapshotMsg で返す。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SetEffectPreviewStateMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t restartSeq{ 0 };
		ZNPROPERTY(Field = 3) uint8_t loop{ 1 };
		ZNPROPERTY(Field = 4) uint8_t floor{ 1 };
		ZNPROPERTY(Field = 5) uint8_t move{ 0 };
		ZNPROPERTY(Field = 6) uint8_t paused{ 0 };
		ZNPROPERTY(Field = 7) uint32_t snapshotSeq{ 0 };
		/** 描かない Part(index = cook 産物の Part 番号。1 = 隠す。Hide / Solo。空 = 全部描く。シミュレーションは続く)。 */
		ZNPROPERTY(Field = 8) ProductSpan<uint8_t> hiddenParts{};
	};

	/**
	* エディタ → ランタイム: UI レイアウトのライブプレビューの状態(宣言的全量。UiLayoutEditor.md P2)。
	* markup = オーサリング JSON(前回と同じなら作り直さない = アニメ状態を飛ばさない)。
	* selectedPath = 選択ノードのデータ子インデックス列("0/2/1"、ルート = ""、解釈できなければ選択なし)。
	* designWidth / designHeight = 決めた解像度(論理px)。UI はこの大きさでレイアウトし、窓に収まる倍率で映す
	* (窓の大きさでレイアウトが変わらない)。0 = 既定(1920x1080)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SetUiLayoutPreviewStateMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef markup{};
		ZNPROPERTY(Field = 3) ProductStringRef selectedPath{};
		ZNPROPERTY(Field = 4) uint32_t designWidth{ 0 };
		ZNPROPERTY(Field = 5) uint32_t designHeight{ 0 };
	};

	/**
	* ランタイム → エディタ: UI レイアウトプレビューの出来事。kind: 0 = クリックでノードを選んだ(text = パス)、
	* 1 = マークアップを表示した、2 = マークアップを読めなかった(text = 理由。表示は前の状態のまま)、
	* 3 = ドラッグで動かした(text = "パス|x|y"、anchorOffset の確定値)、
	* 4 = 右クリックでメニューを求めた(text = "パス|x|y"、x/y = 窓のクライアント物理 px。選択は直前の 0 で済んでいる)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct UiLayoutPreviewEventMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t kind{ 0 };
		ZNPROPERTY(Field = 3) uint32_t _reserved{ 0 }; // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 4) ProductStringRef text{};
	};

	/** Effect プレビューの Part 1 つの統計(GPU の読み戻し。数フレーム遅れ)。 */
	ZNSTRUCT(Product)
	struct EffectPreviewPartStats final
	{
		ZNPROPERTY(Field = 1)  uint32_t capacity{ 0 };
		ZNPROPERTY(Field = 2)  uint32_t alive{ 0 };
		ZNPROPERTY(Field = 3)  uint32_t spawnedPerSecond{ 0 }; // 送信間隔の間に生まれた数 / 秒
		ZNPROPERTY(Field = 4)  uint32_t nanCount{ 0 };
		ZNPROPERTY(Field = 5)  uint32_t maxAlive{ 0 };         // 流し直してからの最大
		ZNPROPERTY(Field = 6)  uint8_t hasBounds{ 0 };
		ZNPROPERTY(Field = 7)  uint8_t outOfBounds{ 0 };       // 実測 bounds が資産の bounds をはみ出した
		ZNPROPERTY(Field = 8)  uint16_t _reserved{ 0 };        // 4B 整列(パディング決定性)
		ZNPROPERTY(Field = 9)  float boundsMinX{ 0.0f };
		ZNPROPERTY(Field = 10) float boundsMinY{ 0.0f };
		ZNPROPERTY(Field = 11) float boundsMinZ{ 0.0f };
		ZNPROPERTY(Field = 12) float boundsMaxX{ 0.0f };
		ZNPROPERTY(Field = 13) float boundsMaxY{ 0.0f };
		ZNPROPERTY(Field = 14) float boundsMaxZ{ 0.0f };
	};

	/** Effect プレビューの Channel 1 本の統計(送信間隔の間の合計)。 */
	ZNSTRUCT(Product)
	struct EffectPreviewChannelStats final
	{
		ZNPROPERTY(Field = 1) uint32_t written{ 0 };
		ZNPROPERTY(Field = 2) uint32_t overflow{ 0 };
		ZNPROPERTY(Field = 3) uint32_t droppedByGeneration{ 0 };
	};

	/**
	* ランタイム → エディタ: Effect プレビューの指標(約 4 回 / 秒)。エディタのプレビュー下の欄が表示し、
	* NaN・容量超過・bounds のはみ出し・Channel の溢れを目に見える形にする(effect.simulate と同じ量をライブで)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct EffectPreviewStatsMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) float time{ 0.0f };      // 流し直してからの秒
		ZNPROPERTY(Field = 3) uint32_t restarts{ 0 };  // 流し直した回数(loop 含む)
		ZNPROPERTY(Field = 4) ProductSpan<EffectPreviewPartStats> parts{};
		ZNPROPERTY(Field = 5) ProductSpan<EffectPreviewChannelStats> channels{};
	};

	/**
	* Effect プレビューのスナップショットの Part 1 つ(EffectPreviewSnapshotMsg の中)。slots / bytes は親の連結配列の範囲。
	* omitted = 大きすぎて送らなかった(alive と寸法だけ)。
	*/
	ZNSTRUCT(Product)
	struct EffectPreviewSnapshotPart final
	{
		ZNPROPERTY(Field = 1) uint32_t capacity{ 0 };
		ZNPROPERTY(Field = 2) uint32_t alive{ 0 };
		ZNPROPERTY(Field = 3) uint32_t slotOffset{ 0 };    // slots の先頭(要素数 = alive)
		ZNPROPERTY(Field = 4) uint32_t particleOffset{ 0 }; // bytes の中の保存属性 SoA
		ZNPROPERTY(Field = 5) uint32_t particleBytes{ 0 };
		ZNPROPERTY(Field = 6) uint32_t displayOffset{ 0 };  // bytes の中の表示 SoA
		ZNPROPERTY(Field = 7) uint32_t displayBytes{ 0 };
		ZNPROPERTY(Field = 8) uint8_t omitted{ 0 };
		ZNPROPERTY(Field = 9) uint8_t _reserved0{ 0 };      // 4B 整列(パディング決定性)
		ZNPROPERTY(Field = 10) uint16_t _reserved1{ 0 };
	};

	/**
	* ランタイム → エディタ: Effect プレビューの粒のスナップショット(属性スプレッドシート。EffectSystem.md §6)。
	* SetEffectPreviewStateMsg.snapshotSeq の変化に応えて 1 回送る。GPU のバッファをそのまま運び、属性の配置
	* (cook が決めた SoA)はエディタが同じ Effect の解析結果で読む。表示順 i の粒 = 保存 SoA の slots[slotOffset + i]、
	* 表示 SoA の i 番目。
	*/
	ZNSTRUCT(Product, CsReader)
	struct EffectPreviewSnapshotMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t snapshotSeq{ 0 };
		ZNPROPERTY(Field = 3) uint32_t step{ 0 };     // 何回目のシミュレーションの結果か
		ZNPROPERTY(Field = 4) float time{ 0.0f };     // Effect の時刻(秒)
		ZNPROPERTY(Field = 5) uint32_t _reserved{ 0 }; // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 6) ProductSpan<EffectPreviewSnapshotPart> parts{};
		ZNPROPERTY(Field = 7) ProductSpan<uint32_t> slots{};
		ZNPROPERTY(Field = 8) ProductSpan<uint8_t> bytes{};
	};

	//--- シーン同期(エディタ → ランタイム。旧 SceneSync ストリームの op 群を型付きメッセージへ統合)---
	// 1 op = 1 メッセージ(順序は TCP+受信 SPSC キューが保証)。エディタ側 ChangeStamp は wire に
	// 載せない(ランタイムは従来から読み飛ばしており、エコーバックも存在しない=編集側の帳簿)。
	// EntityHandle はエディタ採番(越境キー)。applier(SceneSyncWorldApplier)が native へ写像する。

	/** レベルロード開始(スナップショット先頭)。ランタイムは World を空にして受け入れ準備する。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneBeginLoadMsg final
	{
		ZNPROPERTY(Field = 1) Guid level{};
	};

	/**
	* 起動構成(Docs/Design/GameFramework.md §3)。レベル設定・プロジェクト設定の既定の Experience と、プロジェクトの
	* 既定の GameRules。スナップショットのたびと、設定が変わったときに送る(全状態の再送)。ランタイムはエディタの World の
	* WorldGameSettings へ書き、Play 開始時に game world へ写る。
	*/
	/** 衝突チャネル 1 本(プロジェクト設定 Config/Collision.toml。Docs/Design/CollisionChannels.md)。 */
	ZNSTRUCT(Product)
	struct SceneCollisionChannelEntry final
	{
		ZNPROPERTY(Field = 1) ProductStringRef name{};
		ZNPROPERTY(Field = 2) uint8_t bit{ 0 };
		ZNPROPERTY(Field = 3) uint8_t defaultResponse{ 2 };
	};

	/** 衝突プリセット 1 本(名前 → 種別チャネル + 応答表 32 × 2bit)。 */
	ZNSTRUCT(Product)
	struct SceneCollisionPresetEntry final
	{
		ZNPROPERTY(Field = 1) ProductStringRef name{};
		ZNPROPERTY(Field = 2) uint64_t responses{ 0xAAAAAAAAAAAAAAAAull };
		ZNPROPERTY(Field = 3) uint8_t objectChannel{ 0 };
	};

	ZNSTRUCT(Product, CsWriter)
	struct SceneGameSettingsMsg final
	{
		ZNPROPERTY(Field = 1) Guid levelExperience{};
		ZNPROPERTY(Field = 2) Guid projectExperience{};
		ZNPROPERTY(Field = 3) ProductStringRef projectDefaultRules{};
		/** レベル設定の Experience の指定(ExperienceChoice の数値。0 = 継承 / 1 = 指定 / 2 = 構成なし)。 */
		ZNPROPERTY(Field = 4) uint8_t levelExperienceChoice{ 0 };
		/** 衝突チャネル/プリセット(プロジェクト設定。全状態を毎回送る)。 */
		ZNPROPERTY(Field = 5) ProductSpan<SceneCollisionChannelEntry> collisionChannels{};
		ZNPROPERTY(Field = 6) ProductSpan<SceneCollisionPresetEntry> collisionPresets{};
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

	/**
	* コンポーネント付与/更新(upsert)。fields = ZTFS v2 full doc のバイト列。
	* componentId = エディタのセッションのコンポーネント id(オブジェクト参照の解決キー。0 = 参照されない)。
	* fields の中のオブジェクト参照(EntityHandle / ComponentHandle)は wire ObjectRef(16B = entityId + componentId)で入っており、受信側が実行時ハンドルへ変換する。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SceneAttachComponentMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef componentTypeName{};
		ZNPROPERTY(Field = 3) ProductSpan<uint8_t> fields{};
		ZNPROPERTY(Field = 4) uint64_t componentId{ 0 };
	};

	/** コンポーネント除去。 */
	ZNSTRUCT(Product, CsWriter)
	struct SceneDetachComponentMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef componentTypeName{};
		/** 外す個体(エディタのセッションのコンポーネント id)。0 = 旧送信側(その型の最初の 1 個)。 */
		ZNPROPERTY(Field = 3) uint64_t componentId{ 0 };
	};

	/**
	* エンティティ完成(Spawn + 全 AttachComponent の後)。ランタイムは World::NotifyEntityReady を発火し、
	* 物理/アニメーション/描画の結線が cooked 実体化(PrefabInstantiator)と同じ契約で追従する。
	* 既存エンティティへの後付け(AddComponent)では送らない(OnComponentAdded 観測で足りる)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SceneEntityReadyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t entityId{ 0 };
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

	/**
	* ランタイム → エディタ: カメラ速度段階(camera.speed 1..8)のローカル変更通知(RMB+ホイール・コンソール)。
	* エディタ → ランタイム便は console command `camera.speed N`(viewport.icons と同型)なので専用 Set メッセージは無い。
	* 永続はエディタ(EditorGeneralConfig.CameraSpeed)、接続時にエディタが初期値を送る。
	*/
	ZNSTRUCT(Product, CsReader)
	struct CameraSpeedChangedMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t level{ 4 };
	};

	/**
	* ランタイム → エディタ: デバッグ用 Pause/Step の状態(Docs/Design/PlayPause.md §10)。真実はランタイム(GameWorld の時計)で、
	* 変化したときだけ送る。エディタ → ランタイム便は console command(play.pause / play.resume / play.togglepause / play.step)。
	* pauseRequested && !pauseEffective = 予約(準備完了で止まる)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct PlayStateMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t playing{ 0 };
		ZNPROPERTY(Field = 2) uint8_t pauseRequested{ 0 };
		ZNPROPERTY(Field = 3) uint8_t pauseEffective{ 0 };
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

	/**
	* エディタ → ランタイム: operation の委譲(Docs/Design/GameVerificationLoop.md §7.1・AgentOperations.md)。
	* name = operation 名(`game.step` 等)、paramsJson = request record の JSON。ランタイムの RuntimeOperationSubsystem が
	* 名前でハンドラへ配り、RuntimeOperationResultMsg で同じ requestId を返す(同期でも後のフレームでもよい)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct RuntimeOperationMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 2) ProductStringRef name{};
		ZNPROPERTY(Field = 3) ProductStringRef paramsJson{};
	};

	/** ランタイム → エディタ: RuntimeOperationMsg の応答。ok=0 のとき error に理由。resultJson は response の JSON(`{}` 可)。 */
	ZNSTRUCT(Product, CsReader)
	struct RuntimeOperationResultMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t requestId{ 0 };
		ZNPROPERTY(Field = 2) uint8_t ok{ 0 };
		ZNPROPERTY(Field = 3) ProductStringRef resultJson{};
		ZNPROPERTY(Field = 4) ProductStringRef error{};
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

	/**
	 * 接続直後の最初の 1 通(ランタイムの身元。Docs/Design/RuntimeTargets.md §5)。エディタはこれで接続を見分ける:
	 * launchId が自分の発行した「編集ビューポート用」の値なら固定の接続先(シーン同期等)、それ以外は操作対象の候補。
	 * purpose: 0=不明 1=編集ビューポート(--embedded) 2=ゲーム実行。launchId/instanceName は起動引数
	 * (--launch= / --instance-name=)の写し(手動起動なら空)。
	 */
	ZNSTRUCT(Product, CsReader)
	struct TargetHelloMsg final
	{
		ZNPROPERTY(Field = 1) ProductStringRef runtimeInstanceId{};
		ZNPROPERTY(Field = 2) ProductStringRef launchId{};
		ZNPROPERTY(Field = 3) uint8_t purpose{ 0 };
		ZNPROPERTY(Field = 4) ProductStringRef instanceName{};
		ZNPROPERTY(Field = 5) uint32_t processId{ 0 };
		ZNPROPERTY(Field = 6) ProductStringRef projectDir{};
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

	/**
	* ランタイム → エディタ: ビューポートでの編集(コンポーネント編集 visualizer)で変えたコンポーネントの値。
	* fields = ZTFS v2(名前キー)の完全 document(C++ WriteNamedFieldDocument。エディタ → ランタイムの
	* SceneAttachComponentMsg と同じ codec)。オブジェクト参照・Transient は入っていない = エディタは今の値のまま残す。
	* phase = GizmoTransformPhase(Begin=0 操作前の値 / Live=1 操作中(間引き)/ Commit=2 確定)。TransformChangedMsg と
	* 同じ 3 相で、エディタは Begin で自分の値を控え、Live は Undo に積まず反映、Commit で控えへ戻してから Undo 1 件にする。
	* componentId = エディタのセッションのコンポーネント id(同じ Entity に同型が複数あっても個体を取り違えない)。
	* **型ごとのメッセージは作らない**: どの型の編集もこの 1 通で戻る(Docs/Design/ComponentEditVisualizer.md)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct ComponentFieldsChangedMsg final
	{
		ZNPROPERTY(Field = 1)  uint64_t entityId{ 0 };
		ZNPROPERTY(Field = 2)  uint64_t componentId{ 0 };
		ZNPROPERTY(Field = 3)  uint8_t phase{ 0 };
		ZNPROPERTY(Field = 4)  uint8_t _reserved0{ 0 };  // 8B 整列(パディング決定性)
		ZNPROPERTY(Field = 5)  uint16_t _reserved1{ 0 };
		ZNPROPERTY(Field = 6)  uint32_t _reserved2{ 0 };
		ZNPROPERTY(Field = 7)  ProductSpan<uint8_t> fields{};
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
		/**
		* 描画機能のショーフラグ(C++ ShowFlags のビット集合)。0 は「全部 OFF」ではなく
		* **未設定**として扱い、ランタイムは既定(全部 ON)へ倒す — 旧エディタから来た
		* メッセージでポストプロセスが全部消えないようにするため。
		*/
		ZNPROPERTY(Field = 9) uint32_t showFlags{ 0 };
		ZNPROPERTY(Field = 10) uint32_t _reserved2{ 0 }; // 8B 整列
	};

	/** ランタイム → エディタ: シーンペイン窓の埋め込み準備完了(HWND)。 */
	ZNSTRUCT(Product, CsReader)
	struct SceneViewportReadyMsg final
	{
		ZNPROPERTY(Field = 1) uint64_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint64_t hwnd{ 0 };
	};

	//--- 地形ブラシ(ProceduralLandscape.md §3.3 L1-c)---
	/**
	* エディタ → ランタイム: 地形ブラシツールの状態(宣言的全量。変更のたび送る)。
	* enabled=1 の間、ランタイムは担当ビューポートの素の LMB ドラッグをブラシとして捕捉し、World 内の
	* 対象の地形(選択中のエンティティに TerrainComponent があればそれ、無ければ最初の TerrainComponent)の編集層 layerId に適用する。ストローク終了(release)ごとに触った
	* セクタの差分を TerrainEditSectorDeltaMsg で返す。ブラシ円はランタイムが描く(ProceduralLandscape.md §8.2 (f))。
	* 書き込み先はエディタが決め、ランタイムは編集セッションに束縛する(§8.2 (c)): layerId が変わってもドラッグ中・
	* 読み戻し待ちの間は保留し、終わってからセッションを張り直す。heightAlpha/heightUnit の変更も張り直し(エディタは先に
	* TerrainEditBaseAdjustMsg で寄与の差を送る)。
	* canWrite=0(書ける層が無い・ロック・非表示・alpha 0)の間はストロークを始めない(円は「編集不可」の色)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainBrushToolMsg final
	{
		ZNPROPERTY(Field = 1) uint8_t enabled{ 0 };
		ZNPROPERTY(Field = 2) uint8_t mode{ 0 };        // 0 Raise / 1 Lower / 2 Flatten / 3 Smooth / 4 Erase(TerrainBrushMode)
		ZNPROPERTY(Field = 3) uint8_t canWrite{ 0 };
		/** 1 = 均すの目標高さ = ストローク開始地点の地表の高さ(targetHeight は使わない)。0 = targetHeight(ワールド Y)。 */
		ZNPROPERTY(Field = 11) uint8_t flattenFromStart{ 1 };
		// Field 4 = 旧 layerIndex(uint32。2026-09-25 に layerId へ置換 = 欠番)
		ZNPROPERTY(Field = 5) float radius{ 8.0f };
		ZNPROPERTY(Field = 6) float hardness{ 0.5f };
		ZNPROPERTY(Field = 7) float strength{ 0.5f };    // m / スタンプ(筆圧 1)
		ZNPROPERTY(Field = 8) float targetHeight{ 0.0f };
		ZNPROPERTY(Field = 9) float heightAlpha{ 1.0f }; // 層の alpha / 単位(合成に使う。エディタの層設定の写し)
		ZNPROPERTY(Field = 10) float heightUnit{ 0.01f };
		/** 書き込み先の編集層(TerrainEditLayer.Id)。空 = 書き込み先なし。ランタイムは反響するだけ(層構成を知らない)。 */
		ZNPROPERTY(Field = 13) Guid layerId{};
		/**
		* 書き込み先の種類(ProceduralLandscape.md §13.5): 0 = 高さ(Paint 層 = GPU で彫る)/ 1..4 = WorldData Paint0..3
		* (ランタイムは彫らず、スタンプを TerrainBrushStampsMsg でエディタへ返す。エディタが CPU で塗って
		* TerrainWorldDataUploadMsg で表示へ写す)/ 5 = 植生インスタンス(§13.9。ランタイムが地表に個体を生成して
		* FoliageBrushMsg で返し、エディタが FoliagePaintedComponent へ書く。Shift = 消す)。
		*/
		ZNPROPERTY(Field = 14) uint8_t target{ 0 };
		/** 1 = ペンタブレットの筆圧をスタンプに載せる(強さ × 筆圧。WM_POINTER)。0 = 筆圧を無視(常に 1)。 */
		ZNPROPERTY(Field = 15) uint8_t penPressure{ 0 };
		/**
		* 1 = ブラシが OFF でも編集セッションを張っておく(ProceduralLandscape.md §13.10 セクタ差分ライブ反映)。
		* エディタは地形スプラインの変更を TerrainEditBaseAdjustMsg(セッション宛て)で表示へ写すので、
		* 地形をアタッチしている間はセッションが要る。0 = 従来(ブラシ ON のときだけ張る)。
		*/
		ZNPROPERTY(Field = 16) uint8_t liveSession{ 0 };
		// ---- §13.13 ブラシの選択肢(CPU 正本 BrushApply.h の TerrainBrushParams と 1:1)----
		/** フォールオフ: 0 Smooth / 1 Linear / 2 Spherical / 3 Tip(TerrainBrushFalloff)。 */
		ZNPROPERTY(Field = 17) uint8_t falloff{ 0 };
		/** 蓄積上限(m)。> 0 なら 盛る/削る はストローク開始時の差分から ±buildup まで。0 = 無制限。 */
		ZNPROPERTY(Field = 18) float buildup{ 0.0f };
		/** 形: 0 Circle / 1 Alpha(マスク画像 = TerrainBrushMaskMsg)/ 2 Pattern(マスクをワールド XZ に敷き詰め)。 */
		ZNPROPERTY(Field = 19) uint8_t shape{ 0 };
		/** マスクの回転(ラジアン)。 */
		ZNPROPERTY(Field = 20) float maskRotation{ 0.0f };
		/** Pattern の周期(m)。 */
		ZNPROPERTY(Field = 21) float patternScale{ 16.0f };
		/** 1 = 反転(盛る ⇄ 削る / 塗る → 引く / 植生 置く → 消す)。押下中の Shift と排他的論理和で効く(パネルの「消す」道具 = 反転 ON)。 */
		ZNPROPERTY(Field = 22) uint8_t invert{ 0 };
	};

	/**
	* エディタ → ランタイム: ブラシのマスク画像(§13.13 形 = Alpha/Pattern)。u8 グレースケール(行優先・width×height)。
	* data 空 = マスク無し。ツール状態とは別に送る(画像は大きい・変更が稀)。再接続時はエディタが再送する。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainBrushMaskMsg final
	{
		ZNPROPERTY(Field = 1) uint32_t width{ 0 };
		ZNPROPERTY(Field = 2) uint32_t height{ 0 };
		ZNPROPERTY(Field = 3) ProductSpan<uint8_t> data{};
	};

	/**
	* ランタイム → エディタ: WorldData ペイント(target ≠ 0)のスタンプ列(§13.5)。毎フレーム 1 通(phase 0)、
	* 離したとき 1 通(phase 1・stamps 空)。stamps = float32 LE の (x, z, pressure) の並び(ワールド XZ)。
	* mode/invert/radius/hardness/strength は押した時点のツール値(ストローク中に変わっても使わない)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct TerrainBrushStampsMsg final
	{
		ZNPROPERTY(Field = 1) Guid terrainGuid{};
		ZNPROPERTY(Field = 2) uint32_t strokeId{ 0 };
		ZNPROPERTY(Field = 3) uint32_t target{ 0 };   // 1..4 = Paint0..3
		ZNPROPERTY(Field = 4) uint32_t phase{ 0 };    // 0 = スタンプ / 1 = ストローク終了
		ZNPROPERTY(Field = 5) uint32_t invert{ 0 };   // 1 = Shift(足す ⇄ 引く)
		ZNPROPERTY(Field = 6) float radius{ 8.0f };
		ZNPROPERTY(Field = 7) float hardness{ 0.5f };
		ZNPROPERTY(Field = 8) float strength{ 0.5f }; // 1 スタンプ(筆圧 1)で足す割合(0..1)
		ZNPROPERTY(Field = 9) ProductSpan<uint8_t> stamps{};
		/** 地形 Entity のワールド平行移動(エディタが Origin と合わせてテクセルへ換算する)。 */
		ZNPROPERTY(Field = 10) float translationX{ 0.0f };
		ZNPROPERTY(Field = 11) float translationY{ 0.0f };
		ZNPROPERTY(Field = 12) float translationZ{ 0.0f };
	};

	/**
	* ランタイム → エディタ: 植生ブラシ(target = 5。§13.9)。置く = ランタイムが各スタンプの円内に決定的な乱数で個体
	* {x, y, z, yaw, scale}(ワールド。y は地形の高さ)を生成して返す(data = float32 LE × 5 × N)。消す(erase=1)= スタンプの
	* (x, z) の並び(float32 LE × 2 × M。エディタが半径内の個体を消す)。phase 0 = 今フレームぶん / 1 = ストローク終了(data 空)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct FoliageBrushMsg final
	{
		ZNPROPERTY(Field = 1) uint32_t strokeId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t phase{ 0 };
		ZNPROPERTY(Field = 3) uint32_t erase{ 0 };
		ZNPROPERTY(Field = 4) float radius{ 8.0f };
		ZNPROPERTY(Field = 5) ProductSpan<uint8_t> data{};
	};

	/**
	* エディタ → ランタイム: WorldData の u8 層 1 ノードぶん(257²)を GPU 常駐テクスチャへ上書きする(§13.5)。
	* slot = TerrainWorldDataSlot(4..15 の追加層。10..13 = Paint0..3)。層が無ければ作って行テーブルへ登録する。
	* 表示(地表合成・実行時生成の viability)へすぐ効く。保存/cook の正本はエディタの bulk。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainWorldDataUploadMsg final
	{
		ZNPROPERTY(Field = 1) Guid terrainGuid{};
		ZNPROPERTY(Field = 2) uint32_t slot{ 10 };
		ZNPROPERTY(Field = 3) uint32_t lod{ 0 };
		ZNPROPERTY(Field = 4) uint32_t gridX{ 0 };
		ZNPROPERTY(Field = 5) uint32_t gridZ{ 0 };
		ZNPROPERTY(Field = 6) ProductSpan<uint8_t> data{};
	};

	/**
	* エディタ → ランタイム: Paint 層のセクタ差分を上書きする(Undo/Redo・開いたアセットの復元)。
	* delta = int16 LE 257²(132,098 B)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainEditUploadDeltaMsg final
	{
		ZNPROPERTY(Field = 1) uint32_t sectorX{ 0 };
		ZNPROPERTY(Field = 2) uint32_t sectorZ{ 0 };
		/** 1 = セッション開始時の既存差分(cooked は含み済み → ランタイムは base を戻す)。0 = Undo/Redo の上書き。 */
		ZNPROPERTY(Field = 3) uint32_t initial{ 0 };
		ZNPROPERTY(Field = 4) uint32_t _reserved0{ 0 };
		ZNPROPERTY(Field = 5) ProductSpan<uint8_t> delta{};
		/**
		* 宛先の編集セッション id(TerrainEditSessionBeganMsg::sessionId の反響)。ランタイムは現在のセッションと
		* 違う id を捨てる(張り直し前のセッション宛ての差分を新しいセッションへ当てない)。0 = 不明(旧送信側)で受理。
		*/
		ZNPROPERTY(Field = 6) uint32_t sessionId{ 0 };
		/**
		* 宛先の層(セッションが束縛している層 = TerrainEditSessionBeganMsg::layerId の反響)。ランタイムは違う層宛てを捨てる
		* (セッションの delta テクスチャは 1 層ぶんなので、別層の値を当てると表示が狂う)。
		*/
		ZNPROPERTY(Field = 7) Guid layerId{};
	};

	/**
	* エディタ → ランタイム: セッション外の層の変化を base に足す(ProceduralLandscape.md §8.2 (e))。
	* offsets = float32 LE 257²(m。エディタが α·u·(後 − 前) を計算する。int16 差は範囲を超え得るので float)。
	* 別層のストローク / 侵食層の Undo/Redo、層の可視・alpha の変更(段階 3)で使う。宛先セッションの照合は Upload と同じ。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainEditBaseAdjustMsg final
	{
		ZNPROPERTY(Field = 1) uint32_t sessionId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t sectorX{ 0 };
		ZNPROPERTY(Field = 3) uint32_t sectorZ{ 0 };
		ZNPROPERTY(Field = 4) uint32_t _reserved0{ 0 };
		ZNPROPERTY(Field = 5) ProductSpan<uint8_t> offsets{};
	};

	/**
	* ランタイム → エディタ: 地形編集セッションが始まった(対象アセット・束縛した層・セクタ数)。エディタは**この layerId の層**
	* (現在の選択ではない)に既存の差分があるセクタを TerrainEditUploadDeltaMsg(initial=1)で送り返す(cooked との二重適用を防ぐ)。
	* layerId が空 = 書き込み先なしのセッション(円の表示だけ。initial は不要)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct TerrainEditSessionBeganMsg final
	{
		ZNPROPERTY(Field = 1) Guid terrainGuid{};
		// Field 2 = 旧 layerIndex(2026-09-25 に layerId へ置換 = 欠番)
		ZNPROPERTY(Field = 3) uint32_t sectorsX{ 0 };
		ZNPROPERTY(Field = 4) uint32_t sectorsZ{ 0 };
		/** セッション開始ごとに増える id(1 始まり)。エディタは以後の TerrainEditUploadDeltaMsg::sessionId に載せて返す。 */
		ZNPROPERTY(Field = 5) uint32_t sessionId{ 0 };
		ZNPROPERTY(Field = 6) Guid layerId{};
	};

	/**
	* ランタイム → エディタ: ストローク終了時に触ったセクタの Paint 層差分(int16 LE 257²)。エディタは
	* TerrainAsset の EditLayerHeightDeltas[layer] のセクタ矩形へ書き戻し、Undo 用に前後を保持する。
	* terrainGuid = 地形アセット、strokeId = 同じストロークのセクタ群をまとめる id(Undo 1 段)。
	* layerId = **セッションが束縛している層**(ツールの現在値ではない。ストローク中に選択が変わっても開始時の層)。
	* 侵食結果は layerId が空(strokeId の kTerrainErosionStrokeIdBit で区別し、エディタが Procedural 層 "Erosion" を探す/作る)。
	*/
	ZNSTRUCT(Product, CsReader)
	struct TerrainEditSectorDeltaMsg final
	{
		ZNPROPERTY(Field = 1) Guid terrainGuid{};
		ZNPROPERTY(Field = 2) uint32_t strokeId{ 0 };
		// Field 3 = 旧 layerIndex(2026-09-25 に layerId へ置換 = 欠番)
		ZNPROPERTY(Field = 4) uint32_t sectorX{ 0 };
		ZNPROPERTY(Field = 5) uint32_t sectorZ{ 0 };
		ZNPROPERTY(Field = 6) uint32_t sectorsX{ 0 };  // 地形のセクタ数(エディタが source 寸法と突き合わせる)
		ZNPROPERTY(Field = 7) uint32_t sectorsZ{ 0 };
		/** このストロークで送るセクタの総数と通し番号(エディタは全部揃ってから Undo 1 段にまとめる)。 */
		ZNPROPERTY(Field = 8) uint32_t sectorCount{ 0 };
		ZNPROPERTY(Field = 9) uint32_t sectorIndex{ 0 };
		ZNPROPERTY(Field = 10) ProductSpan<uint8_t> delta{};
		ZNPROPERTY(Field = 11) Guid layerId{};
	};

	/** 侵食ベイクの結果は TerrainEditSectorDeltaMsg で返す。その strokeId にこのビットが立つ(ブラシのストロークと区別)。 */
	inline constexpr uint32_t kTerrainErosionStrokeIdBit{ 0x80000000u };

	/**
	* エディタ → ランタイム: 侵食ベイクの開始(ProceduralLandscape.md §3.1 Procedural 層 / §9 L7)。World 内の最初の地形の
	* LOD0 合成済み高さ(物理高さ)を入力に GPU ベイク(RenderScene::GetTerrainErosionBake)を回し、完了したら全セクタの
	* 差分(後 − 前 / heightUnit)を TerrainEditSectorDeltaMsg(strokeId = kTerrainErosionStrokeIdBit | bakeId、
	* layerId = 空)で返し、物理と表示を侵食後の高さへ更新する。パラメータは TerrainErosionParams と 1:1。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct TerrainErosionBakeMsg final
	{
		ZNPROPERTY(Field = 1) uint32_t seed{ 1 };
		ZNPROPERTY(Field = 2) uint32_t dropletCount{ 200000 };
		ZNPROPERTY(Field = 3) uint32_t maxLifetime{ 64 };
		ZNPROPERTY(Field = 4) uint32_t erosionRadius{ 3 };
		ZNPROPERTY(Field = 5) uint32_t thermalIterations{ 8 };
		ZNPROPERTY(Field = 6) uint32_t _reserved0{ 0 };
		ZNPROPERTY(Field = 7) float inertia{ 0.05f };
		ZNPROPERTY(Field = 8) float sedimentCapacityFactor{ 4.0f };
		ZNPROPERTY(Field = 9) float minSedimentCapacity{ 0.01f };
		ZNPROPERTY(Field = 10) float depositSpeed{ 0.3f };
		ZNPROPERTY(Field = 11) float erodeSpeed{ 0.3f };
		ZNPROPERTY(Field = 12) float evaporateSpeed{ 0.01f };
		ZNPROPERTY(Field = 13) float gravity{ 4.0f };
		ZNPROPERTY(Field = 14) float initialWater{ 1.0f };
		ZNPROPERTY(Field = 15) float initialSpeed{ 1.0f };
		ZNPROPERTY(Field = 16) float thermalTalusTan{ 0.7f };
		ZNPROPERTY(Field = 17) float thermalRate{ 0.5f };
		ZNPROPERTY(Field = 18) float heightUnit{ 0.01f }; // 結果差分の int16 1 単位(m)
	};

	/** ランタイム → エディタ: 侵食ベイクの状態(state 0 開始 / 1 進行中 / 2 完了 / 3 失敗。progress 0..1)。 */
	ZNSTRUCT(Product, CsReader)
	struct TerrainErosionStatusMsg final
	{
		ZNPROPERTY(Field = 1) Guid terrainGuid{};
		ZNPROPERTY(Field = 2) uint32_t bakeId{ 0 };
		ZNPROPERTY(Field = 3) uint32_t state{ 0 };
		ZNPROPERTY(Field = 4) float progress{ 0.0f };
		ZNPROPERTY(Field = 5) uint32_t _reserved0{ 0 };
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
