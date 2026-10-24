# Skeleton / AnimClip の source 形式(authoring artifact)

作成: 2026-09-13。AssetSystemV2 の三態(XXXAsset → cook → XXXProduct → ResXXX)に Skeleton と AnimClip を乗せる設計。
ランタイム側(AnimClipProduct / AnimSampling)は AnimationModel.md §1 のまま変えない。

---

## 1. 決定

- **source は C# のアセット**(ZTFS payload+bulk)。ツール出力を source の代わりに置かない。
  - `SkeletonAsset`: `Name` / bulk `Joints`('ZSKA')/ `PreviewMesh`(EditorOnly。プレビューとサムネイルの見た目メッシュ)
  - `AnimClipAsset`: `Name` / bulk `Tracks`('ZANA')/ `Skeleton`(EditorOnly。取り込み時に確定)/ `ExtractRootMotion`(cook 設定)
- **authoring 形式は「一定レートで再サンプルした非圧縮」**。UE(一様サンプルの生キー)と Unity(毎フレーム評価→カーブ)が
  同じ結論で、FBX のカーブ表現(補間モード・レイヤー・コンストレイント)は SDK の外で忠実に再評価できないため。
- **cook が product を導く**(MeshCookHost: `ZenCookSkeleton` / `ZenCookAnimClip`)。ルートモーション抽出、uniform スケール縮退、
  将来のサンプルレート変更・圧縮(ACL)・トラック間引きはすべて cook の責務。authoring 側は変わらない。
- **ツールは artifact を出し、C# が最終アセットを所有する**(メッシュの geometry artifact と同じ契約)。scene.json の
  `skeleton` / `clips[].file` が artifact を指し、`ISceneAnimationComposer`(実装: Mesh モジュール)が組む。

## 2. artifact レイアウト(MeshCook/ImportedAnimation.h が真実)

- `ZSKA` v1: `[magic][version u16][reserved u16][jointCount][namesByteCount]` + joint 56B × N(親→子順・pathHash・
  parentIndex・bind TRS)+ 名前('\n' 連結)。
- `ZANA` v1: `[magic][version u16][reserved u16][jointCount][frameCount][sampleRate f32][rootJoint u32]` +
  pathHash u64 × J + rotations f32×4 + translations f32×3 + scales f32×3(全て frame-major・float32・per-axis スケール)。
  ルートモーションは未抽出(`rootJoint` が抽出対象を示す)。
- 読みは magic/version/サイズ整合を全検証(不正は false = fail-loud → 再インポート)。バージョン不一致は現状 fail-loud
  (ZMGI と同じ)。10 年運用で「読めるが古い」を吸収したくなったら Parse に版分岐を足す(レイアウトは追加のみ)。

## 3. データフロー

```
Fbx2Asset ──skeleton.zska / <clip>.zana──▶ C# import(ISceneAnimationComposer.Compose / MergeReimport)
        ──SkeletonAsset / AnimClipAsset(.znasset: ZTFS + bulk)──▶ cook(SkeletonCooker / AnimClipCooker → MeshCookHost)
        ──SkeletonProduct / AnimClipProduct(ZPRB)──▶ ResSkeleton / ResAnimClip
```

- 取り込み: 同名(stem)の既存は `MergeReimport`(identity・編集プロパティ維持)。旧形式(product 直置き)は同時に移行。
- 右クリック Reimport / ソース変更監視 / `zen reimport-scene` は同じ経路。
- サンプルレートはシーンの時間モード(不明時 30Hz)。取り込みオプションでの上書きは未実装(必要になれば ZANA は不変で
  Fbx2Asset 側のオプションだけ足す)。

## 4. 移行(旧形式 → source 形式)

- 旧形式 = ツール product が source を兼ねていたファイル(payload が ZPRB)。
- `SceneAnimationComposer.MigrateLegacyInPlace`: ネイティブ `ZenConvertLegacyAnimationAsset` で product → artifact
  (抽出済みルートモーションを root トラックへ戻す=情報を落とさない)→ source に包む(AssetId・封筒記録維持)。
- 入口は 2 つ、実体は 1 つ: エディタ起動時(初回スキャン後)と `zen migrate-animation-sources`。
- 未移行の source が cook に来たときは `LegacyProductPassthrough` がそのまま product として通す(互換層)。
  **全プロジェクトの移行後に削除する(目安 2026-12)**。

## 5. 既知の課題(別件)

- SkinnedMesh の量子化 AABB は Fbx2Asset が「cook 既定(ルートモーション抽出あり)」のポーズで sweep している。
  ユーザーが `ExtractRootMotion` を切ると境界が足りない可能性がある。本来は cook 側でメッシュとクリップから決める値。
- ZANA はフロートカーブ・マーカー・開始時刻オフセットを持たない(必要時に版を上げて追加)。
