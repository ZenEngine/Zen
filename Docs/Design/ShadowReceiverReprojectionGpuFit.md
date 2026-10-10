# 受光面の再投影カリングを GPU フィット SDSM で動かす

状態: 実装済み(2026-10-10)。`r.Shadow.Meshlet.Occlusion` の既定は 0 のまま(既定を 2 にするかは別のカメラ・動かしたときの見た目を確かめてから)。

## 1. 目的
影のカスケードのカリング「受光面の再投影」(`r.Shadow.Meshlet.Occlusion 2`。GDC 2026 Anvil p.48・REAC 2025 Capcom p.53〜60:
今フレームのシーン深度 = 見えている受光面をカスケードのライト空間へ投影し、その footprint の受光面の最遠より奥のキャスターを描かない)を、
既定の GPU フィット SDSM(`r.Shadow.SDSM 1` + `r.Shadow.SDSM.Gpu 1`)でも使えるようにする。

## 2. 変更前の状態(2026-10-10 にコードで確認。この変更で §3 のとおり直した)
- GPU フィットではカスケードの行列が GPU のフィットバッファ(`ShadowCascadeFit.slang`。カスケードごとに 256B、+0 に viewProj の列 4 本)にしか無い。
- `CascadedShadowRenderer::RenderCascades` の GPU フィットの分岐は「履歴二相 / 受光面再投影とも非対応(行列が CPU に無い)」として、
  `AddReceiverHzbPasses` を呼ばず `BuildCascadeCullView(..., fitBuffer, nullptr)`。
- `AddReceiverHzbPasses` は CPU で `reproj = cascadeViewProj × invMainViewProj` を合成して定数で渡す(`ShadowReceiverHzb.slang` の `CsReceiverScatter`)。
- カリングの遮蔽判定 `IsOccludedByHzb`(`MeshletCull.slang`)は `gMeshletCull.prevViewProj`(受光面再投影では今フレームのカスケード行列)で
  球を投影する(`ComputeHzbProbeOrtho`)。フラスタム平面と lodScale は既にフィットバッファから読む(`cascadeFitSrv`)。
- 実測(Venice c01・CPU フィット):受光面再投影で影の三角形 3,097 万 → 1,168 万(−62%)、ShadowCascade 8.85 → 3.66 ms、
  GPU 全体 18.35 → 13.3〜13.8 ms。画像は遮蔽なしと差がぶれの範囲(水面の揺らぎだけ)。

## 3. 方針
1. **散布**(`CsReceiverScatter`): フィットモード(定数 `cascadeFitSrv != 0xFFFFFFFF`)では、`reprojMatrix[0]` に `invMainViewProj` を入れ、
   シェーダで world = (invMainViewProj × ndc) / w → カスケード clip = 列0·x + 列1·y + 列2·z + 列3(フィットバッファ。影のラスタ
   `MeshletShadowRaster.slang` の `TransformToLightClip` と同じ読み方)。ortho なので clip.w = 1。それ以外の処理(範囲外・InterlockedMax)は同じ。
   定数は既存のパディング 1 つを `cascadeFitSrv` にする(サイズ不変)。カスケード数はフィットの 4 固定。
2. **遮蔽判定**(`IsOccludedByHzb`): `occlusionOrtho && cascadeFitSrv 有効` のとき、プローブの行列をフィットバッファの列 4 本から作る
   (`transpose(float4x4(col0, col1, col2, col3))` = `mul(M, p)` が列の線形結合と一致)。それ以外は従来どおり `prevViewProj`。
3. **C++**: GPU フィットの分岐で `occlusionReproject` なら `AddReceiverHzbPasses(graph, meshlet, 4, /*cpuViewProj*/ nullptr, fitBuffer)` を
   積み(フィットバッファを SrvCompute で読む宣言 = フィット CS → 散布の依存を RG が張る)、`BuildCascadeCullView(..., fitBuffer, &receivers)`。
   async のスコープも同じ(散布・SPD・カリングを compute キューへ)。マルチビュー融合はそのまま使える(受光面再投影は単相)。
4. 履歴二相(mode 1)は GPU フィットでは引き続き非対応(前フレームの行列の対を CPU で持つ作りのため)。今回の対象外。
5. **キャスターの位置は今フレームの変換で判定する**(Codex 設計レビュー 1 巡目の [重大]。CPU フィットの mode 2 にもあった不具合)。
   遮蔽判定は履歴二相のために前フレームの変換(`TransformPointPrev` と前フレームのスケール)で球を作っていたが、受光面の再投影の HZB は
   **今フレーム**の受光面なので、動くキャスターが「受光面の奥」から「受光面の手前」へ動いたフレームに旧位置で判定して影が消える(単相なので救済も無い)。
   カリングの定数に `occlusionCurrentFrame`(パディング 1 つ)を足し、立っているときはインスタンス段・クラスタ段とも今フレームの中心・半径を使う。
   フィットバッファの行列を使うのも `occlusionCurrentFrame` のときだけにする(履歴二相の前フレーム行列と取り違えない)。

## 4. 正しさ
- 散布とカリングが同じフレーム・同じフィットバッファの行列を使う(どちらも同じグラフでフィット CS の後に読む)ので、CPU フィット版と同じ判定になる。
- フィット CS は同じフレームのシーン深度から行列を作る。受光面の散布も同じシーン深度 = 行列と受光面がずれない。
- 既存の制限は同じ: 深度に無い受光面(フォワード半透明)への影は落ちない。Venice の運河の水面は、水面の下の底が深度にあり、
  水面を影にするキャスターは底も影にするので残る(c01 で画像差なし。推測を含む)。

## 5. 検証
- テスト 1(フィットの読み方): 光を傾けた非対称な配置(受光面は画面の半分だけ・キャスターは中心から外す)で、
  「CPU 定数の受光面再投影」と「フィットバッファ(手作り。カスケード 1 の区画 = +256 に正しい行列、カスケード 0 の区画には別の行列)」の
  生存クラスタ数と可視リストが一致し、期待値(受光面の手前のキャスターだけ残る)とも一致すること。散布側・プローブ側の読み方を
  それぞれ壊す(転置・区画の取り違え)と落ちることを確認する。
- テスト 2(動くキャスター): 前フレームは受光面の奥・今フレームは受光面の手前へ動いたキャスターが、受光面の再投影で残ること
  (前フレームの位置で判定すると消える = 修正前は落ちる)。
- 実フィット CS と async の経路は Venice の実行(三角形数が CPU フィット版とほぼ一致)と RenderChecks で確かめる(単体テストでは手作りバッファ)。
- Venice c01: GPU フィットで Occlusion 0 / 2 の三角形数・時間・画像。CPU フィット版と三角形数がほぼ一致すること。
- 既定を 2 にするかは、別のカメラ・動かしたときの見た目を確かめてから(ユーザー判断)。

## 6. 結果(2026-10-10)
- テスト(`MeshletVisBufferTest`):
  - `ShadowReceiverReprojectionReadsGpuFitCascade`: 傾けた光と軸に沿った光の 2 通りで、GPU フィットの経路(単一ビュー・一括カリング)が CPU の行列の経路と
    残るキャスターの集合まで一致。軸に沿った光では B と D だけが残る。
  - `ShadowReceiverReprojectionUsesCurrentCasterPosition`: 前フレームの位置では消え、今フレームの位置(単一ビュー・一括カリング)では残る。
  - わざと壊して落ちることを確認: プローブの転置 / プローブの区画 / 散布の区画 / 散布の x と y の取り違え / 前フレームの位置。
  - 検出できないもの: 本番のビュー組み立て(`CascadedShadowRenderer::BuildCascadeCullView`。非公開)で `occlusionCurrentFrame` を立て忘れること。
- Venice c01(1080p・RTX 3070・Profile・GPU フィット SDSM・2 巡):

  | | 影の三角形(4 カスケード) | ShadowCascade | GPU 全体(Graphics) |
  |---|---|---|---|
  | Occlusion 0 | 3,097 万 | 9.25 / 9.22 ms | 19.33 / 18.82 ms |
  | Occlusion 2 | 1,168 万(−62%) | 3.79 / 3.81 ms | 14.43 / 13.49 ms |

  三角形数は CPU フィット + Occlusion 2 と一致。画像は Occlusion 0 同士のぶれ(平均差 2.64)と同じ程度(2.55)で、差は水面の揺らぎだけ。
