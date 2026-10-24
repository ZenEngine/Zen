# 資産の世代切り替え契約(準備 → 旧世代を使い続ける → フレーム境界で切り替え → 遅延破棄)

2026-09-27 起草。地形の再ロード(ライブ cook / 保存 → 再 cook / hot-reload)でヒッチとちらつきが出た件の設計側の答え。
「通知を 1 回にする」ではなく、**新世代をいつ使用可能とみなし、誰が切り替え、旧世代をいつ捨てるか**を契約として固定する。

## 0. 計測(2026-09-27・Debug・PL_TerrainBaseline 23 ノード・4×4 セクタ・`stats.FramePhases 30`)

| 事象 | どこで | 占有 | 根拠 |
|---|---|---|---|
| 地形 GPU 実体の生成(全ノードの bulk 読み + テクスチャ upload) | Extract(binder の Sync) | **max 191 ms** | `Terrain を解決 21:30:48.095 → GPU 実体を生成 48.283` = FramePhases Extract 191.203 |
| 地形コリジョンの結線し直し(HeightField 16 セクタ) | Sim(WorldPhysicsAttachment) | **max 314 ms** | `読み直された 48.291 → コリジョンを結線 48.605` = FramePhases Sim 313.809 |
| ライブ cook 本体 | エディタのバックグラウンド | 851 ms(フレームは止めない) | `ライブ cook 851 ms` |
| 修正前の二重生成(退役世代の復活) | Extract ×2 + Sim ×2 | 上の 2 つがもう 1 回 | ログ `GPU 実体を生成` ×2 / `編集セッション開始` id=2,3 |
| サムネイル(cook に失敗するメッシュ 3 件) | Sim | 要求時 max 34.6 ms、中止のたび max 9.7 ms | FramePhases 21:33:40 / 21:33:44。10 秒待機はフレームを止めない(600 フレーム = 約 4 秒周期の観察待ち) |

→ 1 回の再ロードで **約 0.5 秒のフレーム停止**(191 + 314)。二重生成は修正済み(§1)。残りは §2 の契約で「準備を非同期に・切り替えを 1 フレームに」する。
サムネイルはヒッチの主因ではない(周期的な数十 ms 未満)。

### 0.1 同期点だけの時間(§3-1・2026-09-27・同条件・ログの計測を分離)

`TryBindTerrain` を形状構築(`PhysicsWorld::CookShape` = ワールドに触れない)と公開(`AdoptShape` + `CreateBody`)に分け、binder の Sync を生成(`ResolveTerrain` = bulk 読み + GPU 実体)とインスタンス差し替え(`Release` + `Acquire`)に分けて計った。

| 部位 | 準備(非同期にできる) | 同期点(公開・差し替え) |
|---|---|---|
| 描画: 初回ロード | 生成 150.5 ms | 差し替え 0.07 ms |
| 描画: 再ロード | 生成 113.2 ms | 差し替え 0.06 ms |
| 物理: 初回ロード | 形状構築 272.7 ms(16 セクタ) | Body 登録 2.24 ms |
| 物理: 再ロード | 形状構築 273.9 ms | 旧 Body 除去 0.39 ms + Body 登録 0.10 ms |

同期点の合計 ≦ 3 ms(§2.3 の目標 5 ms の内側)。停止の 99% は準備側 = §3-4 でワーカーへ出せば、再ロードのフレーム停止は数 ms になる見込み。
`TryBindTerrain` は形状構築と Body 登録の 2 段に分けたまま残す(§3-4 の準備側への移動はこの境界で切る)。

### 0.2 §3-2〜§3-4 実装後(2026-09-27 22:40・同条件・ライブ cook → 再ロード 1 回)

| 部位 | ワーカー(フレームを止めない) | メインスレッド |
|---|---|---|
| 描画: bulk 読み + 共有トポロジの頂点列生成 | 137 ms | — |
| 描画: GPU 実体の生成(トポロジ 5 段の GPU 化 35 ms + ノードテクスチャ 23 × ≤16 枚 16 ms) | — | **51 ms**(FrameBegin の採用判断内) |
| 物理: HeightField 形状 16 セクタ | 362 ms | — |
| 採用 → 物理の公開(旧 Body 除去 + 登録) | — | 0.1 ms |
| 採用 → 描画のインスタンス差し替え | — | 0.14 ms |
| フレーム末の退役(保持 0) | — | ≈0 |

`stats.FramePhases 30`: 切り替えフレームの max = **Sim 53.7 ms**(修正前 Sim 314 + Extract 191 = 505 ms)。Extract 2.1 ms。
残る 51 ms の内訳は「世代ごとに同じ内容を作り直している共有トポロジの GPU 化(35 ms)」が大半 → §3-6 で共有した(下)。
ノードテクスチャ 16 ms は Debug の D3D12 テクスチャ生成 23 ノード分(Release では小さい見込み・未計測)。

### 0.3 §3-6/§3-7 実装後(2026-09-27 22:59・同条件・連続 2 回の再ロード)

| | メインの GPU 実体生成 | 内訳 | 切り替えフレームの max |
|---|---|---|---|
| 再ロード 1 回目(gen 3) | 20.9 ms | トポロジ 0.1 ms(共有を参照)+ ノードテクスチャ 13.6 ms | Sim 22.4 ms |
| 再ロード 2 回目(gen 4) | 8.0 ms | トポロジ 0.002 ms + ノードテクスチャ 6.8 ms | (計測窓外) |

修正前 505 ms → **約 22 ms**(Debug)。残りはノードテクスチャの D3D12 生成だけ(Release で再計測する価値あり)。

### 0.4 ノード層を Texture2DArray 化した後(2026-09-27 23:22・同条件)

| | メインの GPU 実体生成 | 内訳 | 切り替えフレームの max |
|---|---|---|---|
| 再ロード(gen 3) | **3.2 ms** | トポロジ 0.001 ms + ノードテクスチャ 1.7 ms(配列 ≤16 本 + 1 スライス SRV 368 個) | **15 ms 超えなし**(`stats.FramePhases` の閾値以下) |

ノード × 層の独立テクスチャ(23 × ≤16 = 368 本の D3D12 リソース)を「層ごとの Texture2DArray(ノード = スライス)」にした
(ProceduralLandscape.md §4.4 の計画。読み手は 1 スライスビューの SRV = 行テーブルの契約は不変。ストリーミングの土台 = スライスが常駐枠になる)。
修正前 505 ms → 3 ms。

## 1. 直したこと(参照操作から生成を排除・退役世代の復活禁止)

- `RenderTerrainSystem::Resolve` は **Invalidate で退役した世代以下のキーを再生成しない**(`IsRetiredGeneration`・Warning ログ)。旧 ResTerrain を握った参照者
  (再ロード直後の component / エディタのサブシステム)が退役世代を復活させる経路を構造的に閉じた。
- `RenderResourceBridge::FindTerrain`(参照専用)を足し、`ResolveTerrain` は退役世代なら bulk を読む前に nullptr。
- `TerrainBrushSubsystem` の世代確認 / セッション開始 / 侵食 / WorldData 上書きは Find のみ(生成は地形 binder の Sync だけ)。
- テスト: RendererTests `TerrainEditGpuTest.RetiredGenerationIsNeverResolvedAgain`。実機: 再ロード 1 回 = GPU 実体 1 回・セッション張り直し 1 回・コリジョン 1 回。

## 2. 契約(2026-09-27 レビュー 2 件を反映した版。§3 の 1〜7 まで実装/確認済)

原則: **準備は部位ごとに独立して非同期。採用(adopt)は「依存関係が揃った単位」で 1 回。切り替えは各スレッドの自分の同期点。準備を待つためにフレームは止めない。準備中は旧世代を使い続ける。**
(初版の「他の消費者を待たない」は「依存関係が揃った単位で採用する」に置き換えた = 地形として壊れた組み合わせを公開しない。)

### 2.1 世代・要求・採用
- `requested`(applier が最後に要求した世代・単調増加)/ `adopted`(採用済み世代)/ 消費者ごとの `used[X]`(今使っている世代)を別に持つ。通知には entity・component・資産 id・`requestId` を載せる。
- **地形の採用単位 = 描画(CPU 資産 + GPU 実体)と物理(HeightField 形状)**。両方が Ready になって初めて `adopted = N`。片方でも失敗したら **両方とも旧世代を維持**(採用しない)。部位の失敗は `OnResourceGenerationFailed` で必ず通知し、再要求は最新状態で(3.2)。
- 川・道の帯メッシュ・植生・配置は、旧地形との組み合わせを許容できるものだけ独立更新(自分の Sync で自分の世代を使う)。地形との接続や高さの一致が必須な部位があれば採用単位に加える(今は無い)。
- **編集セッションは採用単位に含めない**(含めると「切り替わってから張る」と循環する)。編集セッションは **従属消費者** = 採用後、描画と物理の使用世代が一致してから再開する。

### 2.2 準備(非同期・独立)
- CPU 資産(bulk 読み・node view)、GPU 実体(`TerrainRenderResource::Create` + upload + Flush + コピー完了 fence = 描画側から安全に使える状態)、物理形状(全セクタの HeightField **形状**。Body 登録は含めない)を、それぞれワーカー / upload キューで用意する。
- 現状の `TryBindTerrain` はセクタごとに同期 `CreateBody`(形状構築込み 314 ms)。形状構築 **と Body の作成(非公開)** を準備側へ出し、物理世界への **公開(有効化)と旧 Body の除去は 1 つの物理ステップ境界で一括**に行う。分割してよいのは非公開の準備までで、公開を数フレームに分けない(同じステップで旧世代と新世代のセクタが混在する)。
- Body の作成・登録が失敗し得るので、**失敗し得る準備(形状構築 + Body 作成)を済ませてから Ready** とする。Ready = 「公開するだけの状態」。公開自体が失敗する設計にしない。
- 同時に準備する世代数に上限(例 2)。上限を超える要求は最新に集約する(2.4)。

### 2.3 切り替え(各スレッドの同期点)
- `adopted = N` になったら: 物理は物理ステップの境界で Body を N へ、描画は描画入力スナップショットに載った世代に従って(N+1 パイプラインでは 1 フレーム遅れ)、編集セッションは `used[Render] == used[Physics] == N` になってから張る。
- 採用前に消費者が N へ進むことはない(採用判断と各スレッドの切り替えを分ける = 全スレッドを止めて一斉に切り替える必要はない)。
- 切り替えの同期点の作業は「参照の付け替え / TerrainFeature インスタンスの差し替え / Body の登録・除去」だけ(目標 ≤ 5 ms)。

### 2.4 連続 reload と完了順
- 要求は最新に集約する: `requested = max`。古い要求の完了では巻き戻さない(`gen < requested` の完了は採用せず解放)。準備中の古い世代はキャンセル可能ならキャンセル、不可能なら完了後に捨てる。
- entity 削除 / 参照先の変更 = 進行中の要求を `Cancelled`。受け手は `requestId` が一致しない通知を捨てる。

### 2.5 編集との競合(編集リビジョン)
- 資産の世代とは別に **編集リビジョン**(エディタ側の変更カウンタ)を持ち、cook 要求はそのときのリビジョンを結果に持たせる。
- **採用の順序(固定)**: (1) 編集の受付停止(新しいストロークを始めない)→ (2) 未確定の編集と非同期読み戻しの反映完了(`FinishStroke` を待つ・読み戻しを回収)→ (3) リビジョンの**再**検証(結果のリビジョン == 現在)→ (4) 採用。検証を確定の前にすると、確定で検証結果が古くなる。待機中もフレームは進める(止めない)。(3) で不一致なら採用せず旧世代を維持し、編集の受付を再開して最新状態で再要求する。
- 初版では古い結果への差分再適用(旧世代への編集を新世代へ写す)は作らない。「確定した編集が新世代に含まれている」ことを (3) で確認して採用する、だけ。
- 採用前(準備中)の編集は旧世代の編集セッションで続けてよい(旧世代は生きている)。採用したら描画・物理の使用世代が一致してからセッションを張り直す(従属消費者)。
- **暫定条件(編集リビジョンが未実装の間)**: 編集セッションがアクティブ(ストローク中・未確定・読み戻し待ち)なら採用しない。編集が確定してアイドルになった時点で、最新状態で cook を要求し直してから採用する = 編集中の採用を禁止する。

### 2.6 寿命(保持そのものを根拠にする)
- 描画・物理・編集セッション・描画入力スナップショット・非同期ジョブ・読み戻しは、**使っている世代を明示的に保持**する(`TerrainGenerationRef` = 参照カウント付きハンドル)。切り替え通知の数を数えない。
- 破棄条件 = CPU 側の保持が無く(参照 0)、かつその世代を参照した GPU 処理(描画・upload・読み戻し)が fence で完了している。`RenderTerrainSystem` は今の `Invalidate`(検索から外す + 退役通知の即時発行)を、`Supersede(id, N)`(N 未満の生成禁止・旧世代は Find 可)/ 保持 0 + fence での退役通知 / `DrainRetired` の実破棄、に分ける。
- 失敗した世代・採用されなかった世代も **破棄条件は同じ**(保持 0 + その世代を参照した GPU 処理・キャンセルできなかった準備ジョブ・upload の完了 fence)。退役通知だけは省略してよい(誰も使用世代として持っていない)。

### 2.7 部分更新との関係
- ブラシの base 補正 / セクタ差分(§13.10)は世代切り替えではない(採用済み世代の上で書く)。今の経路のまま。

## 3. 実装の順(小さく)
1. ~~計測の分離: 同期点だけの時間(Body 登録/除去・インスタンス差し替え)を取る~~ → §0.1(同期点 ≦ 3 ms・準備 ≧ 99%)。
2. ~~`RenderTerrainSystem` の `Invalidate` を Supersede / 保持 0 退役 / Drain に分割し、`TerrainGenerationRef` を導入~~ → **実装済(2026-09-27)**。
   - `TerrainGenerationRef`(ZnRenderer/TerrainGenerationRef.h)= コピーで +1・破棄で −1 の保持ハンドル(メインスレッド専用)。`RenderTerrainSystem::Hold / HoldCount`。
   - `Supersede(id)` = 常駐中の全世代を置き換え予定 + その世代以下の再生成禁止(Find 可・Resolve は既存を返す)。`DrainRetired` = (1) 前回 retire 分の実破棄 → (2) 置き換え予定 かつ 保持 0 を retire(退役リスナー通知)。2 段 = retire したフレームの描画はその実体を読んでいない。`Invalidate(id)` は強制(保持を見ない。終了処理/テスト用)。
   - 保持者: `TerrainInstance::hold`(binder の `Acquire(HoldTerrain(..))`)・`TerrainEditSession::Begin(TerrainGenerationRef,..)`・`TerrainErosionBake::Begin(TerrainGenerationRef,..)`・`FoliageBindingState::terrainHold` / `BiomeBindingState::terrainHold`(WorldData テーブルを CS 定数へ写した世代)。描画入力スナップショットは今は地形を持たない(N+1 化したら snapshot が持つ)。
   - reload(`RenderSceneBinder::ApplyAssetPathRegistered`)は `SupersedeTerrain` に置換 = **新世代の Ready まで旧世代が描画・編集に残る**(即時 retire = ちらつきの経路を閉じた)。
   - 実機の順序(2026-09-27 22:13): Reload → 解決 → GPU 実体生成 → インスタンス差し替え(0.10 ms)→ 物理結線し直し → 編集セッション張り直し → **フレーム末に旧世代を退役(保持 0)**。修正前は Reload 時点でセッションが閉じ地形が消えていた。
   - テスト: RendererTests `TerrainEditGpuTest.SupersededGenerationLivesWhileHeld` / `RetiredGenerationIsNeverResolvedAgain`。
3. ~~地形の採用判断(描画 + 物理)を置き、Reload 通知での即 detach をやめる~~ → **実装済(2026-09-27)**。
   - Engine `WorldTerrainGenerationAdoption`(ZnEngine/Terrain/WorldTerrainGenerationAdoption.h・per-world サブシステム・FrameBegin priority 100)。Poll は毎フレーム `World::ComponentsOf<TerrainComponent>()`(型索引。`WorldTypeIndex.md` §6)で地形を集める(全 Entity 走査ではなく地形の数に比例)。要求表 `_requests` は Entity 単位なので、同じ Entity に地形が 2 個あっても `FindComponentByType` と同じ最初の個体だけを扱う。消費者 = `ITerrainGenerationConsumer`(`PrepareTerrainGeneration` → Preparing/Ready/Failed・`DiscardTerrainGeneration`・`CanAdoptTerrainGeneration`)。登録は EngineLoop::RegisterWorldSubsystems で描画/物理より先(破棄が後)。消費者は初回の poll/Sync で自分を登録する(無い World = プレビュー等は従来どおり binder が切り替える)。
   - 採用 = 全消費者 Ready かつ全消費者 CanAdopt → `TerrainComponent::SetTerrain(新世代)`。Failed = 旧世代維持 + Discard + ログ(再要求は次の世代)。連続 reload は最新に集約(古い準備は Discard)。
   - 消費者: 描画 = `TerrainRenderBinder`(準備 = `RenderResourceBridge::PrepareTerrain`。Sync は component の世代に従うだけ = ロード済み参照の差し替えを自分で書かない)/ 物理 = `WorldPhysicsAttachment`(準備 = `CookTerrainSectorShapes`。公開 = 採用後の `ValidateTerrainResources` → `TryBindTerrain` が準備済み形状で Body 登録)/ 編集 = `TerrainBrushSubsystem`(従属消費者: Ready 固定・`CanAdopt` = ドラッグ中 / 読み戻し待ち / ペイント中 / 侵食ベイク中でない = §2.5 の暫定条件)。
   - 「Reload 通知での即 detach」は ResourceManager 側(新世代のロード投入に必要)は残し、描画側の即 retire を Supersede に替えた(§3-2)。
   - 実機 22:26: 形状を準備 → GPU 実体生成 → 採用 → Body 公開(形状構築 0.008 ms・登録 0.14 ms)→ セッション張り直し → インスタンス差し替え → 退役。編集中の採用待ち(CanAdopt=false)は実機で未確認(ストローク中に reload する手順が要る)。
4. ~~GPU 実体生成と HeightField 形状構築を準備側(ワーカー)へ~~ → **実装済(2026-09-27)**。数字は §0.2。
   - 物理: `PrepareTerrainGeneration` が `TerrainPrepareJob`(TResourcePtr で新世代をピン・PhysicsHeights はメインで常駐させてからワーカーは読むだけ)を TaskSystem へ。完了まで Preparing。TaskSystem 無し = 同期。
   - 描画: `RenderResourceBridge::PrepareTerrain`(bulk 読み + `TerrainRenderResource::BuildTopology` をワーカー → 完了後の呼び出しでメインが層テクスチャ解決 + `Resolve`(GPU 化))。`TerrainRenderView::topology` に事前構築を渡すと Create は GPU 化だけ。`ResolveTerrain`(同期)は残す(初回ロード / 採用判断の無い World / 植生・バイオームの結線)。
   - Body 登録の分割は不要(0.1 ms)。
5. 編集リビジョンとライブ cook の採用条件 → **既存の仕組みの組み合わせで満たしていることを確認(2026-09-27)。追加実装なし**:
   - エディタ `TerrainEditContribution._liveGeneration` = cook に影響する編集のリビジョン(`RequestLiveCook` のたびに +1: 生成物/順序/マテリアル/設定の指紋・生成物レイヤーの下の編集/Undo/表示・不透明度)。`CookLiveAsync` はスナップショット時のリビジョンを持ち、cook 完了後に **再検証**(`generation != _liveGeneration` なら公開せず `_liveDirty` でもう一周 = 最新に集約)。= §2.5 の (3)(4)。
   - 足し算で出せる編集(Paint 層のストローク)は cook に含まれなくても、採用後のセッション張り直しで `SendInitialDeltas`(D0 の再登録 + base 補正 `base := cooked − α·u·D0`)が合成結果を一致させ、`UploadDelta` の読み戻しが物理/CPU 高さに追従する = 差分の再適用に相当(初版では作らない、としていたが既存の base 補正がその役)。
   - ランタイム側 = §3-3 の `CanAdoptTerrainGeneration`(ストローク中・読み戻し待ち・ペイント中・侵食ベイク中は採用しない)= §2.5 の (1)(2)。確定後のストロークが生成物の下なら `RequestLiveCook` が新しい cook を要求し、採用済みの世代はその次で置き換わる。
   - 作らなかったもの: ランタイム側でリビジョンを照合する口(エディタが古い結果を公開しないので不要)。ストローク中の reload での採用待ちは実機未確認(手順が要る)。
6. ~~共有トポロジを世代間で共有~~ → **実装済(2026-09-27)**。**ノード層の Texture2DArray 化も実装済(§0.4・ProceduralLandscape.md §4.4)**。`RenderTerrainSystem::TopologyKey` {sampleSpacing, heightOffset, heightScale, lodCount} → `SharedTopology`(lods + refs)。`Resolve` が `AcquireSharedTopology` して `TerrainRenderView::sharedTopology` で渡す(`TerrainRenderResource` は非所有 = `OwnsTopology()==false`)。参照 0 は `DrainRetired` の実破棄段で破棄。bridge の準備ジョブは `HasSharedTopology` なら CPU の頂点列生成も省く。テスト `SharedTopologyIsCreatedOncePerKey`。数字は §0.3。
7. ~~同時に準備する世代数の上限~~ → **実装済(2026-09-27)**: entity(物理)/ 資産 id(描画)ごとに走行中のジョブは 1 本。古い世代の構築が走行中なら新しい世代は Preparing のまま待ち、終わった古いジョブは捨てて最新を起動する(走っているワーカーは止めない = 資産をピンして走り切る)。
各段で「再ロード 1 回の同期点の max」を記録する(§0.1 / §0.2)。

## 4. 関連
- ProceduralLandscape.md §13.16(基盤の残)・§8.2 (e)(base 補正)・§13.10(セクタ差分)。
- render-scene-write-gate(フレーム末の同期点)・runtime-resource-lifetime・physics-query-scene-bodiless(ワーカー構築の前例)。
