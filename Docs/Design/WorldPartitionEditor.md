# World Partition エディタ(セルグリッド地図 + 矩形ロード領域)

2026-09-13。状態: **エディタ GUI 実装済・実機目視済(Sandbox の PL_Bistro / PL_Sponza)。ランタイムのセルストリーミングは未着手**。
ランタイム側の前提整理は `RenderThread_WorldPartition_FastGeo_Review.md` §5 を参照。

## 1. 何を作ったか

Window > World Partition で開くタブ(`EditorTabWindow`・重複オープンなし・レベル切替に追従)。

- **真上から見た地図**: アクティブレベルの配置物をワールド XZ に落として描く(Y が上なので X=右、Z=下)。
  transform を持つエンティティは点、`StaticMeshAsset.Summary` の bounds が取れたものは footprint 矩形も描く。
- **セルグリッド**: セル一辺(既定 64)と原点はレベルの設定。細かすぎるときは 2^n セル単位で線を間引き、
  1 セルが十分大きいときだけセル座標ラベルを出す。原点を通る X 軸(赤)/ Z 軸(青)。
- **ロード領域**: 左ドラッグでセル矩形を選択 → Load Region / Unload Region(L / U)。Shift+ドラッグ = 即ロード、
  Ctrl+ドラッグ = 即アンロード。右ペインに領域リスト(Go = その領域へ移動 / ✕ = 外す)。Load All / Unload All。
- **配置物の選択**: 点/footprint をクリックで `ISelectionService` へ publish(Ctrl でトグル追加)。エディタ側の選択は地図でハイライト。
- **ナビゲーション**: 中/右ドラッグまたは Alt+左ドラッグ = パン、ホイール = カーソル位置固定ズーム、F / Fit = 全体表示。

## 2. 構成(`ZenEditor.WorldPartition`・`[Module(ModuleKind.Editor)]`)

| 層 | 型 | 役割 |
|---|---|---|
| 純関数モデル | `CellRect` / `WorldPartitionGrid` / `LoadedRegionSet` / `MapCamera` | セル矩形の差分(最大 4 片)・ワールド⇄セル写像・領域の追加/解除(重なりは分割)・パン/ズーム |
| 操作状態 | `WorldMapState` | UI 非依存。ポインタ/ホイール入力 → 矩形選択・即ロード/アンロード・ヒットテスト・ホバー。描画は `Invalidated` で追従 |
| シーン | `EntityMapCollector` / `IEntityFootprintProvider`(`MeshFootprintProvider`) | 階層 TRS(親 ∘ 子: T + R·(S·t))の合成。footprint はメッシュ資産を id ごとに 1 回非同期ロードしてキャッシュ |
| 永続化 | `WorldPartitionLevelExtension`(`IEntityDocumentExtension`, Kind=`worldpartition`) | セルサイズ/原点をレベルの `EntityAsset.Extensions` に JSON ブロブで往復。既定値のままなら書かない。変更は document を dirty(Undo には載せない) |
| ユーザー状態 | `LoadedRegionStore` | ロード領域を `Saved/WorldPartition/<levelId>.json` へ。id の無い未保存レベルは記憶しない |
| UI | `WorldPartitionMapView`(自前描画 `Control`)/ `WorldPartitionView` / `WorldPartitionViewModel` | 色は StyledProperty(既定はダーク)。VM が `ISceneService`/`ISelectionService`/拡張/ストアを結ぶ |

**ロード領域をレベルに入れない理由**: UE と同じく、エディタで何を読み込んでいるかはユーザーの作業状態であり、
マップの内容ではない。ランタイムのストリーミングはセル + streaming source から決まる(未実装)。

## 3. 検証

- `ZenEditor.Tests/WorldPartitionTests`(17): 矩形差分・領域集合・グリッド写像・ズーム不変量・矩形ドラッグ→選択/即ロード・
  ヒット/選択要求・パン/ズーム・保留 Fit・階層 TRS 合成・footprint の回転/スケール・拡張ブロブ往復/壊れたブロブ・ユーザー状態ファイル。
- `ZenEditor.UITests/WorldPartitionViewTests`(5): VM のレベル追従・地図⇄エディタ選択の双方向・セルサイズ編集→レベル dirty・
  領域コマンド→リスト/要約・タブ開閉と購読解除。
- 実機: `zen editor start --allow-eval` → eval で PL_Bistro(1298 entities)/ PL_Sponza(405)を開きタブを表示、
  領域のロード/分割アンロード/リスト/`Saved/WorldPartition/<id>.json` の書き出しを確認(RenderTargetBitmap で撮影)。

## 4. 残課題

- ランタイム: セルの常駐/解除・streaming source・`WorldStreamingSubsystem`(Review §5)。このエディタのセル設定を cook で読む口はまだ無い。
- footprint: `StaticMeshAsset.Summary` が空の旧資産(Bistro/Sponza の大半)は点表示のまま。SkinnedMesh/植生/地形の bounds は未対応。
- 地形やレベル境界の下敷き(ハイトマップのサムネ等)は未描画。
- セルサイズ変更の Undo、Data Layer / HLOD 相当の概念は未着手。
