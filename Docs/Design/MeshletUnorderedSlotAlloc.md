# 影のカリングのスロット確保を順序なしにする(スキャンと二分探索をやめる)

状態: 実装済み(2026-10-10・未コミット)。結果は §5。CVar `r.Shadow.Meshlet.UnorderedSlots`(既定 1。0 = 従来のスキャン)。出典: Bevy 0.15 の仮想ジオメトリ(jms55「Virtual Geometry in Bevy 0.15」
https://jms55.github.io/posts/2024-11-14-virtual-geometry-bevy-0-15/ の fill cluster buffers: 1 インスタンス = 1 ワークグループで
クラスタ ID を書き出し、出力位置は先頭スレッドのアトミックで確保して配る。0.30 → 0.12 ms)。手法だけを参考にし、コードは持ち込まない。

## 1. 現状(Venice c01・Occlusion 2・GPU フィット)
- カリングの流れ: CsInstanceCull(インスタンスごとに予約数を書く)→ CsMeshletCullScan(**1 グループ** 1024 スレッドの
  プレフィックス和でインスタンスごとの先頭スロットを決定的に決め、起動引数を書く)→ CsMeshletCull(1 スレッド = 1 スロット。
  スロット → インスタンスを先頭スロットの表の**二分探索**で引く)→ 詰め。
- 時間: 影 4 カスケードのスキャン `MeshletCullScanMulti` **0.406 ms**(1 グループの起動を 4 回順に = 直列)、主ビューのスキャン 0.092 ms、
  影のクラスタ判定 `MeshletCullMulti` 0.52 ms(二分探索 = スロットごとに log2(インスタンス数) 回の依存した読み込み)。
- 決定的な割り当ては、深度が同じ面の勝者が描画順で決まる主ビュー(VisBuffer)のため(ちらつき防止。MeshletCull.slang の
  CsMeshletCullScan のコメント)。**深度だけを書く影は順序に依らない**(深度テスト Less・SW の InterlockedMin とも、同じ深度なら
  同じ値が残る)= 影は順序を捨ててよい。

## 2. 方針(深度だけのビュー = CSM のカスケードだけ。主ビューは今のまま)
1. ビューの設定 `MeshletCullViewParams::unorderedSlots`(定数 `unorderedSlots`)。`BuildCascadeCullView` が立てる。
2. **カウンタの初期化**: CsInstanceCull の前に、counters[0..16) を 0 にする小さなパス(1 グループ)。
3. **CsInstanceCull**: 予約数を決めた後、wave でまとめて 1 回だけ `InterlockedAdd(counters[byte4])` で先頭スロットを確保し、
   wave 内の排他プレフィックス和で各インスタンスの先頭を決めて visibleInstances の baseOffset へ書く。不可視は予約数 0。
   可視インスタンス数(counters[byte0])も同じく wave でまとめて足す。wave 演算は全レーンが通る形にする(早期の return をやめ、
   不可視 = 予約数 0 で合流)。
4. **CsMeshletSlotFill**(新): 1 グループ(64 スレッド)= 1 インスタンス(2D タイル化・instanceCount グループ)。
   可視なら `slotInstance[base + k] = インスタンス番号`(k < 予約数、base + k < capacity)を書く。
   グループ 0 のスレッド 0 が起動引数(CsMeshletCull の cullDispatchArgs・meshDispatchArgs)を counters[byte4] から書く
   (= スキャンの代わり。インスタンスのカリングが全部終わった後のパスなので合計は確定している)。
5. **CsMeshletCull(CullSlot)**: unorderedSlots なら `slotInstance[slot]` でインスタンスを引く(二分探索をしない)。
   m = slot − baseOffset は従来どおり。
   **処理するスロット = min(予約総数, capacity)**(Codex 指摘: 予約が capacity を超えると、埋めていない表の読み・slotClass・
   ブロックの生存数が容量の外へ出る)。起動引数(埋めのグループ 0 が書く)も、CsMeshletCull の判定の範囲もこの数にする。
   counters[byte4] は予約総数のまま(統計・readback の意味を変えない)。
   **順序ありの経路も同じく容量で切る**(2026-10-10 修正: 以前は予約が容量を超えると、容量の外のスロットも判定して slotClass・
   occludedFlags の容量の外へ書いていた。判定しても可視リストに書けず捨てるだけ)。
6. 詰め(CompactScan / Scatter)・ラスタ・二相(相 2 は退避リストを読む)は変えない。密リストの順序はフレームごとに変わりうる。
7. 単一ビュー(AddPasses)とマルチビュー(AddMultiViewPasses)の両方。マルチビューでは初期化・埋めをビューごとに積む
   (1 パスの中で複数の起動)。
8. slotInstance は uint × capacity(ビューごと。影のカスケード 4 本で 4 × capacity × 4 B)。

## 3. 期待と注意
- 影: スキャン 0.406 ms → 0(代わりに初期化 4 回 + 埋め 4 回)。埋めはスロットあたり 4 B の書き込み。判定の二分探索が消える分
  MeshletCullMulti も縮むはず。計測で確かめる。
- 決定性: 影マップの深度は従来とビット一致のはず(順序に依らない)。RenderCheck の決定性(同じ画を 2 回撮る)も影は保たれる。
  **ただし切り捨てが無いときに限る**(Codex 指摘): 予約が capacity を超える・描画上限(TiledDispatchMeshArgs の 2^22・ビンごとの上限)で
  切れるときは、どれが残るかが確保の順(実行順)で変わる。容量超過は MeshletScene が警告する異常系として扱い、そのときは安全
  (容量の外を読まない・書かない)だけを保証する。
- 主ビュー(VisBuffer の勝者が順序で決まる)には使わない。テストで主ビューの経路が従来のまま(スキャン)であることも確かめる。

## 4. 検証
- 単一ビュー・マルチビューで、unorderedSlots の有無でカリングの結果が**集合として**一致(可視リストを {インスタンス, クラスタ} で
  並べ替えて比較・HW / SW 担当の数・counters の生存数)。起動引数が合計スロット数から正しい。
- 影マップの深度が unorderedSlots の有無でビット一致(SW ラスタ・Masked のビンを含む)。
- インスタンスが 64 を超える(wave をまたぐ)・不可視が混ざる・インスタンス 0 件。
- capacity を超える予約: 結果の一致は求めず、容量の外を読まない・書かない(GBV / デバッグレイヤで落ちない)ことと、処理数 = capacity。
- 壊すと落ちること: 埋めの base を取り違える / wave の確保で 1 レーンだけ足す / 初期化を外す(前フレームの値が残る)。
- Venice c01 の時間(GPU フィット・CPU フィット)。

## 5. 結果(Venice c01・Occlusion 2・2 回とも同じ)
| | 従来(UnorderedSlots 0) | 順序なし |
|---|---|---|
| スキャン `MeshletCullScanMulti` | 0.405 ms | — |
| カウンタの初期化 / 埋め `MeshletSlotFillMulti` | — | 0.018 / 0.17 ms |
| 判定 `MeshletCullMulti` | 0.52 ms | 0.44 ms(二分探索が消えた分) |
| 影のカリングの合計 | **1.02 ms** | **0.725 ms**(−0.30) |
- CPU フィット(async)の経路でも 0.97 → 0.67 ms。影の深度パスの時間は変わらない(同じクラスタを描く)。
- 置き場所: CVar は PipelineCommon、CollectNode が MeshletShadowContext::unorderedSlots へ渡し、BuildCascadeCullView がビューに立てる。
- テスト: `UnorderedSlotsMatchOrderedCullAsSets`(単一ビュー・マルチビューの混在で集合一致。可視 120 インスタンス・LOD0・HW / SW 混在)、
  `MeshletShadowSwRasterMatchesHw`(順序なしで HW / SW の影マップがビット一致)。わざと壊して落ちることを確認: 埋めの先頭のずれ /
  wave の確保で 1 レーン分だけ足す / カウンタの初期化を外す。
- 埋めの 0.17 ms はまだ削れる余地がある(1 インスタンス = 64 スレッドで予約数ぶん 4 B を書く。予約は DAG の全クラスタ)。
