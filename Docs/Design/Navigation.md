# ナビゲーションメッシュ(Recast / Detour)

作成: 2026-10-07。状態: **N1〜N3 実装済・N4 は主要部分を実装(テスト: NavigationTests 35 本 + ScriptingTests 1 本)**。N4 の残りは §6 の末尾。

ゲームの AI・Bot・オートパイロットが「どこを歩けるか」「どう行くか」を引くための仕組み。
最初の利用者は InkTurfShooter の Bot(`InkTurfShooter.md` §3.5・P3-01〜06)。

## 1. 方針(決定)

| 項目 | 決定 | 理由 |
|---|---|---|
| ライブラリ | recastnavigation 1.6.0(zlib。プレビルト `Engine/Thirdparty/recastnavigation`) | 業界標準・タイル化・Crowd/TileCache 同梱 |
| 型の閉じ込め | Recast / Detour の型は `Navigation` モジュールの Private に閉じる(Jolt と同じ) | 利用側へ define 整合を波及させない。差し替え可能 |
| 座標 | Y-up・メートル(Recast と同じ。軸変換なし) | — |
| タイル | **ワールド原点に固定した格子**(タイル (x, z) = floor(座標 / tileSize)。既定 32 m = 0.16 m × 200 セル。tileSize は cellSize で割り切れること = 構築が検査する。割り切れないと格子の幅がずれる: 旧既定 0.15 では 31.95 m)× 32bit の polyRef。容量 `maxTiles`(既定 4096 = 12 bit、1 タイル 1024 ポリゴン)を先に決める。各タイルは自分にかかる三角形だけ(高さの範囲も)で作る | 形を足しても他のタイルのバイト列が変わらない = 部分更新・World Partition の前提。World Partition の 128 m セクタと整数比 |
| 入力 | **衝突形状**(Collider の凸包 / Complex・地形の物理高さ・焼き込み配置)。描画メッシュは使わない | 描画頂点は GPU へ上げた後に解放される。歩けるかは衝突と一致させる |
| 歩ける形状の判定 | Static(RigidBody 無し or Static)のコライダーと地形。Kinematic / Dynamic・クエリ専用・`NavModifierComponent`(ignoreFromBuild)の付いたエンティティは入れない。「Pawn チャネルを Block するか」の判定は未 | キャラクターと同じ規則に寄せる(CollisionChannels.md) |
| エージェント | **種類ごとに別のナビメッシュ**(`NavAgentType` = 名前 + 設定。名前で引く)。既定は 1 種類 "Default" = `CharacterControllerComponent` の既定(半径 0.3・高さ 1.8・登れる段差 0.45・最大傾斜 50°) | 大きさの違う敵・動物を 1 枚のナビで扱うと、通れない所を通る / 通れる所を避ける |
| 決定性 | 同じビルド・同じ入力なら**バイト一致**(逐次構築で保証。テストで固定)。Recast は float なので PlacementCook の整数 lint は使わない | 再現性。差分の検出 |
| 置き場 | 実行時(`Navigation` = Game)。cook 側(N4)は Tool の DLL がこのモジュールを使う(Tool → Game は許可。ランタイム → Cook の依存は増やさない) | Zen.Architecture.sharpmake.cs の規則 |

## 2. モジュール

- `Navigation`(Game): `Public/ZnNavigation/`
  - `NavigationTypes.h` — `NavAgentSettings` / `NavBuildSettings` / エリア ID / 状態コード
  - `NavGeometry.h` — 入力の三角形の集まり(ワールド座標・三角形ごとのエリア)。地形の格子は三角形へ展開して足す
  - `NavMeshBuilder.h` — `BuildNavMesh(geometry, settings) → NavMeshData`(タイルごとに Recast の標準手順。三角形はタイル格子へ振り分けてから処理)
  - `NavMeshData` — 直列化済みのバイト列(ヘッダ + タイル)。product・ファイル・テストで同じ形
  - `NavMesh.h` — `NavMesh`(dtNavMesh を持つ。`Load(NavMeshData)`)と `NavMeshQuery`(最寄り点・経路・直線化・レイ)
  - デバッグ用に辺の線分を取り出す(`CollectDebugEdges`)
- `NavigationTests`(Test): 合成形状で構築とクエリを検証する。
- N2 以降: `NavigationIntegration`(Integration)が World から形状を集め、サブシステム・可視化・C# API をつなぐ。

## 3. 段階

| 段 | 中身 | 状態 |
|---|---|---|
| N1 | `Navigation` モジュール: 形状入力・タイル構築・直列化・読み込み・最寄り点/経路/直線化/レイ・デバッグ辺。テスト(平面・縁の削り込み・壁と隙間・孤島・段差・傾斜・地形の穴・タイル境界・決定性・往復と壊れたデータ・レイ・辺) | **実装済**(`NavMeshBuild.*` 13 本。段差・傾斜の既定をわざと変えると該当テストが落ちることを確認) |
| N2 | World から形状を集める → ワールドのサブシステム `WorldNavigation`(`NavigationIntegration`、EngineLoop の標準セットに登録)で同期構築 → `nav.build` / `nav.draw 1`(その World の描画シーンのデバッグ線 = DebugDraw.md。境界 = 橙・内部 = 緑) | **実装済**(`WorldNavigation.*` 3 本)。入れる: Static(RigidBody 無し or Static)の Box / Sphere・Capsule(外接箱で近似)/ MeshCollider(凸包の三角形 or Complex)・地形の物理高さ(穴は除く・平行移動だけ = 物理と同じ)。入れない: Kinematic / Dynamic・クエリ専用・未ロード(数を出す)。**未**: 焼き込み配置(PlacedInstances)の形・「Pawn を Block するか」の判定(今はクエリ専用だけ除く)・ShowFlag 化・実レベルでの目視 |
| N3 | C# API(`Navigation.FindPath` / `FindNearestPoint` / `Raycast` / `FindAgentType` / `Rebuild`。interop v39)と経路追従 `NavPathFollower`(次の角への水平の向きを返す。移動は `CharacterControllerComponent.SetMoveVelocity(向き × 速さ)`) | **実装済**(`ScriptNavigationTest` = 実 CoreCLR で 8 項目)。**未**: 歩く人の種類をプロジェクト設定に出す・C# の部分更新/保存の API |
| N4 | タイル単位の作り直し(別スレッド)・エリアとコスト・リンク・動く障害物・保存と読み込み(§6) | **主要部分を実装済**。**未**: cook 時の焼き(product・Tool DLL)・地形編集/配置差分への自動追従・WorldData からのエリア・World Partition のタイル常駐(§6 末尾) |

## 5. 範囲・除外・歩く人の種類(2026-10-07。一般的なエンジンとの比較で足した)

- **範囲** `NavMeshBoundsComponent`(NavigationIntegration。メニュー "Navigation/Nav Mesh Bounds"): エンティティの位置を中心とする軸平行の箱
  (半径 = halfExtents × |拡縮|。回転は掛けない)。World に 1 つでもあれば、ナビはどれかの箱にかかるタイルだけに作り、箱の外の
  歩ける面は捨てる(`BuildNavMesh` の bounds 引数。詰めた高さ場の段階で範囲外のスパンを歩けなくする → 縁の削り込みも範囲の境で効く)。
  1 つも無ければ形のある所全部(既定)。
- **除外** `NavModifierComponent`(メニュー "Navigation/Nav Modifier"、`ignoreFromBuild` 既定 true): そのエンティティのコライダーと地形をナビの形に入れない。
  エリア(通りやすさ)の指定は N4 でここに足す。
- **歩く人の種類** `WorldNavigation::SetAgentTypes`: 種類ごとに `NavBuildSettings` を持ち、形は 1 回だけ集めて種類ごとに作る。
  クエリは種類で引く(C# `NavAgentType`。名前からは `Navigation.TryFindAgentType(name, out agent)`)。`nav.draw` は先頭の種類だけ描く。種類の定義をプロジェクト設定へ出すのは N3。
- テスト: `NavMeshBuild.TilesAreAlignedToTheWorldGrid` / `AddingDistantGeometryKeepsOtherTilesIdentical`(遠く・高さの違う形を足しても
  元のタイルはバイト一致)/ `BoundsLimitTheBuild` / `ExceedingMaxTilesFails`、`WorldNavigation.BoundsComponentLimitsTheBuild` /
  `ModifierExcludesEntityFromTheBuild` / `AgentTypesBuildSeparateNavMeshes`(幅 2 m の隙間を半径 0.3 m は通れ、1.5 m は通れない)。

## 6. N4: 部分更新・エリア・リンク・障害物・保存(2026-10-07)

**ライブラリ(Navigation)**
- `BuildNavMeshTiles(geometry, settings, bounds, tiles)`: 指定したタイルだけを作る(純関数 = ワーカーで呼べる)。`NavTilesOverlapping(settings, 箱)` =
  箱にかかるタイル(余白 = 半径 + 3 セルぶん広げる)。`NavMesh::InitializeEmpty` / `ReplaceTiles`(同じ番号を外して足す。空 = 消す)/ `Save`。
- **保存は元のバイト列から**: Detour は addTile したデータをその場で書き換える(リンク等)ので、`NavMesh` はタイルごとの元のバイト列を持ち、
  `Save` はそれを (z, x) の順に書く。→ 部分更新した結果を保存すると、全体を作り直した結果とバイト一致する(テストで固定)。
- **エリア**: 三角形のエリアは重なった面で「番号の大きい方」が勝つ(Recast の規則 = 既定の 63 に負ける)ので、エリアは**箱で塗る**
  (`AddAreaBox`。詰めた高さ場で `rcMarkBoxArea`)。障害物 = エリア 0 の箱(常に最後に塗る = 穴が勝つ)。コストは `NavMeshQuery::SetAreaCost`
  (経路の長さに掛ける。通れなくはしない)。
- **リンク**(`NavOffMeshLink`): Detour のオフメッシュ接続。始点を含むタイルに焼く。双方向 / 一方通行(飛び降り)。
- テスト `NavMeshUpdate.*` 7 本(リンクで島がつながる・一方通行・コストで迂回・障害物の穴・部分更新 = 全体・空から埋める・保存の往復)。

**World(NavigationIntegration)**
- コンポーネント: `NavLinkComponent`(ローカルの始点・終点・半径・双方向)/ `NavObstacleComponent`(箱。回転は外接箱)/
  `NavModifierComponent` に `area`(ignoreFromBuild = false のとき、そのエンティティの形の範囲 + 上 0.5 m を箱で塗る)。
- 歩く人の種類ごとの `areaCosts[64]`(0 = 既定 1)をクエリに入れる。
- **部分更新**: `RequestRebuild(箱)` と、障害物の増減・移動(結線層 `WorldBindingSubsystem` の Bind / Unbind / 変更通知で基準の箱と比べる。5 cm 未満は無視。前後の箱をまとめて頼む。2026-10-26 までは毎フレーム全障害物の箱を作り直して比べていた)→ ゲームスレッドで
  形を集めてコピー → `TaskSystem` のワーカーで `BuildNavMeshTiles` → 次の `Update` で `ReplaceTiles`(1 件ずつ。TaskSystem が無ければ同期)。
  全体の作り直し(`Rebuild`)は走っている部分更新を待って捨てる。ナビメッシュが 1 度も作られていなければ部分更新はしない。
- **保存と読み込み**: `SaveToFile` / `LoadFromFile`(形式 'ZNNB' = 種類ごとに名前 + NavMeshData。名前で種類を合わせる)。コンソール `nav.save <path>` /
  `nav.load <path>`(最後に登録された World = 遊んでいる World)。Sponza で build → save(43 KB)→ load を実機確認。
- テスト `WorldNavigationUpdate.*` 5 本(リンクのコンポーネント・エリアとコスト・動く障害物の別スレッド部分更新・部分更新 = 全体・別 World への読み込み)。

**既知の費用**: 部分更新のたびに World 全体の形を集め直す(作るのはかかるタイルだけ)。大きな World では、かかる範囲の形だけ集める、に変える
必要がある(未)。障害物の追跡は結線層に乗せたので、何も動かないフレームの費用は無い(2026-10-26)。

- 読み込みは全種類を一時のナビへ読んで確かめてから入れ替える(途中で失敗したら何も変えない)。保存は作り直しが残っている間(頼んだ・走っている・失敗した)は拒否する。
- 部分更新で、形が揃っていない収集(未ロードの形がある `skippedNotLoaded > 0`・形が 1 つも無い = World がまだ組まれていない)の結果は
  **どのタイルにも当てない**(失敗として箱を残す)。未ロードの形がどのタイルにかかるか分からないので、空のタイル(消える)も形の入ったタイル
  (欠けた形で作った = 壁を素通りする)も信用できない。保守側なので、World のどこかに未ロードの形がある間は部分更新が止まる。
  区画ごとの入力の依存・準備完了(§7-1・§7-4)を入れるまでの暫定。
- `ReplaceTiles` は見出し(マジック・番号)を確かめ、確保を全部済ませてから元のタイルを外す。足せなければ元のタイルへ戻す。

**N4 の残り(未)**
1. cook 時の焼き: ナビメッシュを資産(product)にして cook で作る。焼き手 = cooked を読む Tool DLL・区画ごと(**§7 で決定**。実装は未)。
   今は `nav.build` → `nav.save` のファイルで代用できる。
2. 地形の編集・配置の差分への自動追従: `RequestRebuild(箱)` はあるが、地形の再結線(`RebuildTerrainSector` / 世代切り替え)と配置の差分からは呼んでいない。
3. WorldData(道・水・傾斜・Paint)からエリアを塗る規則。
4. World Partition のタイル常駐(ランタイムの WP が未実装)。タイルの番号と `ReplaceTiles` / `ListNavMeshTiles` は常駐の単位に使える形にしてある。
5. TileCache(層ごとの圧縮キャッシュでの高速な削り込み)は使っていない(障害物はタイルの作り直しで扱う)。

## 7. データの持ち方(2026-10-07 決定。Codex 相談 `Saved/CodexReview/nav-data-strategy/`)

**決定: 出荷の本線 = 区画ごとに焼いたナビ + 変化した所だけランタイムで作り直す**(Horizon 型の「周りだけランタイム生成」は本線にしない)。
- 根拠: AGENTS.md §7(実行時に初めて分かる予算超過を増やさない・cook で確定 / 検出する)。今の世代の CPU でも、ランタイム生成は締切と
  最悪時間を保証しない。事例: Sunset Overdrive は焼いて(Recast・16 m タイル)後の作品で 128 m の塊をストリーミング、UE5 WP は
  セルごとのチャンクに焼くのが既定。Horizon Zero Dawn はプレイヤーの周りだけランタイム生成(大きさ別 4 枚・障害物で再計算)。
- ランタイム生成は「焼けない理由がある区画」(毎回地形が大きく変わる等)に**区画の明示設定で**限る。「焼き忘れ = cook のエラー」と
  「焼かない区画 = 予備生成」を設定で区別する。エディタ / PIE は焼かずにその場で作る(ただし PIE にも出荷用の焼いたナビを読む経路の確認モードを用意)。
- 区画 = 地形セクタ 128 m = タイル 4×4(タイル幅がちょうど 32 m であることが前提 = 上の割り切れの検査)。

**焼くときの決まり(実装前に固める)**
1. **区画が持つタイル(所有)と、入力として集める形の範囲を分ける**: `bounds` に区画の箱を渡すと、余白の中でも箱の外のスパンを消してから
   削り込むので、区画の継ぎ目が歩ける面の縁になってしまう(`ClearOutsideBounds`)。焼きは「所有するタイル番号」を指定し(`BuildNavMeshTiles`)、
   形は周り(余白 = (ceil(半径 / cellSize) + 3) × cellSize)まで集める。隣の区画の形・エリアも、その区画の焼きの依存(鮮度のハッシュ)に入れる。
2. **焼き手は cooked を読む Tool DLL**(Tool → Game / Integration / Cook は依存規則で許可)。共通の「形 → NavGeometry」の変換を作り、同じビルダーへ渡す。
   ランタイムで World を組んで焼く場合でも、「未ロードの形を数えて飛ばす」今の挙動を焼きの成功にしてはいけない。焼き込み配置の形の収集も要る。
3. product に種類ごとの構築の設定・生成の版・入力の依存ハッシュを持たせる(今のファイル形式 v2 は設定までは持つ)。
4. **世代**: 区画の世代・設定の世代・入力の世代を結果に持たせ、アンロード後に終わった古い結果を採用しない。区画をまたぐリンクの持ち主、
   つながる先が未常駐のときの扱い、既に返した経路を引き直す条件を決める。
5. **予算**: 種類の数 × 常駐タイル数に加え、Detour のコピー・保存用の元バイト列・`lastResult.data`・デバッグ辺・作り直し中の入力と結果を数える。
   実地形・衝突付き植生で「集める〜使える」までの時間・最悪のタイル・障害物が多いとき・区画の出入りのピークを opt-in の計測で測る。

**相談で見つかって直した不具合**(テスト付き。修正を戻すと該当テストが落ちることを確認)
- タイル幅が 31.95 m だった(0.15 m 刻みで 32 m が割り切れない)→ 既定 cellSize 0.16、割り切れない設定は失敗(`TileSizeMustBeAMultipleOfCellSize`)。
- 小刻みに動く障害物を見逃した(前のフレームと比べていた)→ 基準 = 最後に作り直した位置(`SmallObstacleStepsAccumulate`)。
- 焼いたナビを読んでも今の障害物が反映されず、保存時の障害物の穴が残った → 保存形式 v2 に障害物の箱を持たせ、読んだら保存時と今の箱を
  作り直す(`LoadAppliesCurrentObstaclesAndClearsStaleOnes`)。
- 名前だけで種類を合わせ、大きさの違う設定のナビを採用した → 設定を保存して照合、全部確かめてから採用、必要な種類が無ければ失敗
  (`LoadRejectsDifferentAgentSettings`)。
- リンクの識別子が入力全体の並び順に依存し、遠くのリンクで関係ないタイルのバイト列が変わった → 中身のハッシュ(`LinkIdsDoNotDependOnInputOrder`)。
- 部分更新の失敗で頼んだ箱が消え、差し替えの失敗で元のタイルも消えた → 失敗した箱を残す(`HasFailedRebuild`。自動では繰り返さない)、
  足せなかったタイルは元へ戻す(2 巡目: 戻しの確保を外す前に済ませ、見出しの違うタイルは外す前に断る。`FailedReplaceKeepsOriginalTile` =
  壊れた見出し・番号違い・版違い〔外した後で Detour が断る = 戻しの経路〕)。
- 部分更新のたびに全タイルの表示用の辺を作り直していた → `nav.draw` のときだけ作る。**テスト未**。
- タイル削除のテストが削除しなくても通った・テストに固定のドライブのパスがあった → 直した。
- (2 巡目)読んだ直後に保存すると、古い穴の位置を失ったまま穴の残ったナビを書けた → 作り直しが残っている間は保存を拒否
  (`SaveRefusedUntilRebuildsAfterLoadFinish`)。
- (2・3 巡目)形が未ロードの部分更新が焼いたタイルを空で消した・床だけ読めて壁が未ロードだと壁の無いタイルを当てた・形の無い World へ読むと
  障害物の作り直しで焼いたタイルを消した → 形が揃っていない収集の結果はどのタイルにも当てない(`IncompleteGeometryDoesNotReplaceTiles` /
  `LoadIntoEmptyWorldKeepsBakedTiles`)。
- (2 巡目)2 つ目の種類のナビ本体が壊れていても 1 つ目だけ採用した → 一時のナビへ全部読んでから入れ替え(`LoadWithCorruptSecondAgentChangesNothing`)。

## 4. 未決(N2 以降で決める)

1. 形状の列挙 API が無い(物理に三角形の取り出しが無い)。World 走査で組むか、Physics に `CollectTriangles` を足すか。
2. ~~焼く場所~~ → **§7 で決定**(cooked を読む Tool DLL。区画 = 地形セクタ 128 m ごと)。
3. 動的コスト(InkTurf の被覆): 32bit 参照・`DT_VIRTUAL_QUERYFILTER` 無効なので、エリア ID × コストと flags だけ。ポリゴンのエリアを書き換えるか、ライブラリを define 付きで作り直すか。
4. 非同期クエリ: ZnTask は Task を await できない。ネイティブのワーカー → 受け箱 → ゲームスレッドで完了を見る形。
5. 変更への追従: 変更リストは描画が独占。地形の再結線フックと配置の差分に相乗りするか。
6. ライセンス表記: recastnavigation(zlib)のフォルダに LICENSE が無い(プレビルトの zip に同梱するか、Docs に置くか)。
