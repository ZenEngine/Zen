# マテリアルのオブジェクト文脈(Object Position / Bounds / Transform / Per-Instance Random / Exposure)

窓の室内表現(`UeSceneComparison_Findings.md` F-023)など、マテリアルの式が「描いているオブジェクト」の情報を読むためのノードと、
その値をシェーダへ渡す方法。**方針: インスタンスごとの GPU の記録を増やさない**(数万〜数十万インスタンスで効くため。ユーザー指示)。

## 1. 足すノード

| ノード | 出力 | 意味 |
|---|---|---|
| Object Position | Float3 | オブジェクトの原点のワールド位置(行列の平行移動) |
| Object Bounds | Center / Extent(Float3 ×2) | メッシュのローカルの軸平行の範囲(中心と半分の大きさ)。スケール前 |
| Transform Vector / Transform Position | Float3 | ワールド ⇔ オブジェクトの変換(方向は 3×3、位置は平行移動込み) |
| Per-Instance Random | Float1(0〜1) | インスタンスごとに決まる乱数(フレームをまたいで変わらない) |
| Exposure | Float1 ×2(露出・逆数) | 今の画面の露出(自動露出の結果を含む)。発光を露出に依らない明るさで見せるのに使う |

計算のノード(Floor / Ceil / Fmod / Step / Component Mask / Append)は別に足した(インスタンスのデータは要らない)。

## 2. 他エンジンのやり方(公開資料)

- UE(GPUScene): **プリミティブ単位の共有データ**(ローカルの範囲・ワールドの位置など。同じプリミティブの全インスタンスで 1 つ)と
  **インスタンス単位**(行列)を分ける。インスタンスごとの乱数・ローカルの範囲・追加データは**任意の追加分**で、使うプリミティブだけが持つ
  (`FInstanceDataFlags` の bHasPerInstanceRandom / bHasPerInstanceLocalBounds / bHasPerInstancePayloadExtension)。
  Per-Instance Random は個体ごとの定数と説明されている(インスタンス化していないメッシュでの値は公開資料では確かめていない)。
- Unity(BatchRendererGroup / DOTS Instancing): プロパティごとに「全インスタンス共通の 1 値」か「インスタンスごとの配列」かを
  メタデータ(32bit = 31bit のアドレス + 最上位 1bit の「インスタンスごとの配列」の印)で選ぶ。行列は ObjectToWorld と WorldToObject を両方持つ例が多い(逆行列を保存する)。
- 共通: 使わないものに容量を払わない(任意・共有)。逆行列は保存する流儀と、シェーダで作る流儀がある。

## 3. Zen の決定(インスタンスごとの増加 0 B。Codex 相談 1 巡目を反映)

| 値 | 出どころ | 増える量 |
|---|---|---|
| オブジェクト → ワールド | 既存の行列(ラスタ = push 定数 `gModel`、VisBuffer = インスタンス記録の列、水 = 同じ push 定数) | 0 |
| ワールド → オブジェクト | **共通モジュールの一般の逆変換**(3×3 部分の逆 = 余因子の転置 ÷ 行列式)。位置は `A⁻¹(p − t)`、ベクトルは `A⁻¹v`(正規化しない)。法線用の計算(符号だけを使い大きさを捨てる)とは別物。行列式が 0 に近い(ゼロスケール)ときは 0 ベクトルを返す。グラフが読むときだけ生成コードに入る | 0(ALU) |
| Object Position | 行列の平行移動の列(= オブジェクトの原点)。**UE の ObjectPositionWS は範囲の中心**で意味が違う(移植時は Object Bounds の中心を変換して使う) | 0 |
| Object Bounds | メッシュごとの GPU 記録の表(§3.1) | 共有のインスタンスは減る(複製している 48B を番号 4B に)。専用の記録を持つスキン・上書き VB は増える |
| Per-Instance Random | 案 B(§3.2) | 0 |
| Exposure | 描画開始時点で確定している**前フレーム**の全体露出(§3.3) | 1 ビュー 8B |

### 3.1 範囲はメッシュごとの GPU 記録の表に置く(2026-10-09 書き直し)

**旧案(撤回)**: 頂点バッファ先頭 32B のヘッダの +16(植生ストリームの位置)を「拡張記録へのポインタ」に変え、範囲をその先に置く。
メッシュの情報を頂点バッファへ相乗りさせる今の作りをもう一段重ねるだけで、スキンの出力バッファでは 0 になる特例も増えるので捨てた(ユーザー指摘)。

**今の作り(2026-10-09 調査)**
- VertexFactory に当たる層は無い。静的メッシュは 1 つのパック形式(ヘッダ 32B + 16B × N)で、シェーダが `ByteAddressBuffer` から読む。
  任意のストリーム(植生 +16、頂点属性 +20/+24)は同じバッファの末尾に置き、ヘッダの欄で見つける。ヘッダは量子化(+0..15)と
  葉の到達距離(+28)も持つ = **メッシュの情報の置き場が頂点バッファのヘッダになっている**(`MeshVertexPack.h:26-33`)。
- **メッシュの表は GPU に無い**。メッシュの情報はインスタンスごとに複製されている:
  - VisBuffer のインスタンス記録 128B(`MeshletScene.h` `MeshletInstanceGpu`)のうち 48B がメッシュの値
    (境界球 16B + `cullInfoOffsetBytes` / `totalMeshletCount` / `vertexBufferSrv` / `meshletBufferSrv` / `lodCount` / `lodsOffsetBytes` /
    `verticesOffsetBytes` / `trianglesOffsetBytes` の 8 dword)。残り 80B(行列 64B・`maxScale`・`pickingId`・`flags`・`slotTableOffset`)は個体の値。
  - RT の `ShadeEntry` 80B(インスタンス × サブメッシュ)も頂点・インデックスの SRV と位置を複製。
  - メッシュレットのバッファにも別のヘッダ(ストリーミング 16B)がある。
- スキン: 出力 VB のヘッダは CPU が量子化だけ書き、+16..31 は常に 0(植生・頂点属性・葉の到達距離が消える)。
  `VertexCountOfBuffer` は `(大きさ − 32) / 16` で数える(元 VB に末尾ストリームがあると多く数える。元 VB に付くかは未確認)。

**M1 の実装(2026-10-09)**
- インスタンス 80B = 列 4 本 + {meshIndex, pickingId, flags, slotTableOffset}。`maxScale` は保存せず、ローダが列の長さから出す。
- メッシュレコード 80B(`MeshletMeshGpu`)= 境界球 / AABB 中心 + cullInfoOffsetBytes / AABB 半分 + totalMeshletCount /
  {vertexBufferSrv, meshletBufferSrv, lodCount, lodsOffsetBytes} / {verticesOffsetBytes, trianglesOffsetBytes, 予約 2}。
- 持ち主 = `MeshletScene`(`_meshes`。`TGpuSceneArray`)。0 番は全ゼロ = 空き(全ゼロのインスタンス → totalMeshletCount 0 で
  今のカリングのガードがそのまま効く)。共有の記録は (メッシュのアドレス, `Serial()`) で引き、参照数で返す。スキン・頂点差し替え・
  境界を差し替える GPU 範囲(インポスタ)は専用の記録。返した番号は同じフレームで再利用してよい(記録とそれを指すインスタンスは
  同じ `FlushUploads` で届く。インスタンススロットの再利用と同じ)。
- シェーダは `LoadMeshletInstance(instancesSrv, meshesSrv, index)` が 2 段で読んで従来と同じ struct を埋める(読み手の変更は SRV を
  1 つ足すだけ)。async compute のカリングは `MeshesHandle` の読みも宣言する。
- ラスタ経路は表を使わない(O2 で範囲が要るときは描画ごとの push 定数で渡す。36 dword 中 24 使用)。
- `GeometryArena.md`(別作業の設計・未実装)は「インスタンス記録の SRV 欄をアリーナのオフセットに変える」案。M1 で SRV 欄は
  メッシュレコードへ移ったので、あちらはメッシュレコードの欄を変えるだけになる(インスタンス記録・GPU 生成の植生の書き手は触らない)。

**案: メッシュごとの GPU 記録(`MeshGpuRecord`)の表**
- 1 メッシュ(の 1 リソース世代)= 1 記録。中身 = インスタンス記録から移すメッシュの値(SRV 2 本・メッシュレットの位置と数・LOD)、
  境界球、**AABB(中心・半分の大きさ。LOD に依らない未変形メッシュ)**、量子化、ストリームの位置(植生・頂点属性)、葉の到達距離。
- インスタンスは表の**番号だけ**を持つ: VisBuffer の記録は 48B を 4B に置き換える(80B + 4B = 84B。16B 境界に揃えて 96B、
  もう 1 欄削れば 80B)。表は 1 メッシュ 48B + AABB 24B = 72B 程度。
  ラスタの push 定数は常に 0 の `gVertexOffsetBytes` を番号に使う(大きさ不変)。RT の `ShadeEntry` も番号で引ける(後段)。
- スキン・上書き VB のインスタンスは**自分用の記録を 1 つ持つ**。範囲は元メッシュの AABB(未変形)= 0 になる特例が消える。
  - 容量: 専用の記録を持つ個体は 84B + 72B = 156B 程度で、今の 128B より増える。スキン・上書き VB の個数(上書きは地形・海・道など)を
    数えてから、専用の記録にするか「個体の記録に VB の SRV だけ残す」かを決める(Codex 相談: 総量で比べること)。
  - **記録の中身は SRV と境界の差し替えだけでは足りない**(M2 で効く): スキンの出力は量子化の窓をフレームごとに変える
    (`SkinningFeature::SetFrameBounds` は今のスロットだけ更新)ので、今 / 前フレームの復号の値を別に持つ(速度は前フレームの VB を
    その VB の復号で読む)。出力 VB は追加属性(頂点カラー / UV1)を持たないので、属性を元 VB から読むならその資源と位置を記録に明示する。
    未変形の AABB・カリング用の境界・復号の値を区別する。
- 寿命・同期(M1 で書き切る): 所有者、番号の有効範囲と無効値(今は `totalMeshletCount == 0` が空きの印 = 表を引く前に判定が要る)、
  公開順序(記録のアップロードが番号を見る読み手より先 = 表にも RG の依存を宣言する。`GpuSceneArray` と同じ形)、
  旧番号・旧資源の再利用条件(`MeshStreamer` の退役 = `MaxFramesInFlight + 1` 後の解放と揃える)。
  ストリーミングはメッシュの SRV が固定(`MeshStreaming.md` §5)なのでページの到着では記録は変わらない(世代の差し替えとは別)。
- 段取り(大きいので分ける):
  - **M1**: 表を作り、境界・AABB とインスタンス記録の 56B を移す(読み手 = カリング・リゾルブ・ラスタ・速度・影・植生の生成)。
    ヘッダはそのまま(量子化の読み手 ~20 か所は触らない)。インスタンス記録は cook 済みマテリアルのリゾルブ DXIL と共有する凍結契約。
    MaterialCooker の CacheStamp は `ZnShaders` の内容のハッシュなので自動で変わり、全マテリアルが焼き直しになる(手で上げる版ではない)。
  - **M2**: ヘッダの量子化・ストリームの位置・葉の到達距離を表へ移し、頂点バッファを頂点(と任意ストリーム)だけにする。
    `LoadMeshVertex` などの共通ローダが記録を受け取る形に変わる。スキンの出力 VB のヘッダ書き込み・`VertexCountOfBuffer` の推定も消える。
    **M2 も凍結契約の変更**(リゾルブ DXIL は `LoadMeshVertex` を取り込み、ヘッダと `32 + offset` を読む)。加えてメッシュの成果物
    (ストリーミングの根ブロックの配置 `BuildMeshStreamingLayout.cpp` がヘッダの大きさに依存)も変わる = エンジンシェーダ・マテリアル DXIL・
    メッシュの cooked の 3 つを同時に更新し、旧成果物は読まない(版で弾く)。
  - 検証: 量子化の窓が違う連続フレームのスキン(既存 `PingPongKeepsPreviousFrameVertices` は `SetFrameBounds` を呼ばない)、LOD 切替、
    複数ビュー・async compute・表の拡張・世代の差し替えの組み合わせ。依存読みが 1 段増える(カリング: インスタンス → 記録 → 境界、
    リゾルブ: 可視 → インスタンス → 記録 → メッシュレット)ので、共有の多いシーン / 固有メッシュの多いシーンで計測する
    (計測は `DISABLED_` + 検証なしのデバイス)。
  - **O2**(Object Bounds ノード)は M1 の後(AABB を表から読む)。
- 関連: `MeshStreaming.md` の「ジオメトリの SRV をプール全体 1 本 + オフセット」(未設計)は、記録の SRV 2 本をオフセットに変えれば
  同じ表に載る。**アドレスの契約は M1 と同時に設計し、実装は別でよい**(Codex 相談)。表の SRV は一様でも、表から取り出す
  メッシュ別の SRV は非一様のまま(`MeshletGpuScene.slang` のアクセサの `nonuniform` を引き継ぐ)。M1 とまとめても M2 の契約変更は残る。
- 公開資料との比較(Codex 相談): 共有のジオメトリと個体の情報を分けるのは一般的(Haar & Aaltonen 2015 "GPU-Driven Rendering Pipelines"。
  ただし個体の境界も持っており「境界は必ずメッシュの表」という根拠にはならない)。量子化の粒度はクラスタ単位の例もある(Karis 2021 Nanite)。
  Zen の固定 16B の頂点形式ではメッシュ単位の記録が合う。

### 3.2 乱数は行列の未使用欄に種を載せる(案 B)
- CPU の `Matrix44f` は変えない。GPU へ詰める時点で、VisBuffer の記録は列の w(3 つのうち 1 つ)、ラスタの push 定数は行列の 4 行目の 1 つに種(32bit)を入れる。
- ラスタの VS は `mul(gModel, float4(p, 1))` で 4 行目を使っているので、**アフィンの行列を復元する共通関数**へ移す(影・velocity・picking・水を含む全消費側)。
- 種の決め方(配列の位置・可視リストの番号は使わない): CPU の個体 = 安定した個体識別子(エンティティ)のハッシュ / 手続き散布 = 散布の種 + ワールドの格子座標 /
  焼き込み配置 = 保存済みの種。メッシュとインポスタで同じ種。ラスタと VisBuffer で同じ値。

**O3 の実装(2026-10-09)**: 上の 2 点目(ラスタの行列の 4 行目)は採らなかった。ラスタは描画ごとの push 定数(`gInstanceSeed`。インスタンスごとの
GPU の記録ではない)で渡せば、行列を使う全消費側を直さずに済む。
- VisBuffer: インスタンス記録の列 0 の w(アフィンでは常に 0)に種の 32bit を生のビットで載せる。`LoadMeshletInstance` が整数で読み出し、使う側には
  w = 0 を見せる(浮動小数として扱わない = 非正規化数・NaN のビットでも壊れない)。CPU は `BuildInstanceRecord`、GPU 散布は `FoliageScatterGen` が書く。
- 乱数 = `InstanceRandomFromSeed(seed)`(PCG ハッシュの上位 24bit ÷ 2^24)。ラスタと VisBuffer で同じ式。
- 種: CPU の個体は `MeshFeature::SetInstanceRandomSeed`。既定はハンドルから、静的メッシュ・スキンの binder は entity のハンドル(`EntityRenderState::entityRaw`)の
  ハッシュ。**制限**: ランタイムのエンティティは永続の識別子を持たない(エディタのドキュメントの identity = コンテナ + 連鎖 + ローカル id は spawn で
  ハンドルに変わる。`EntityReference.md`)ので、同じレベルを同じ順に読めば同じ値・編集で順が変わると変わる。spawn 時に identity から 64bit の
  安定キーを導いてエンティティに持たせれば binder の 1 か所を差し替えるだけで済む(未着手・ユーザー判断待ち)。
- GPU 散布: 種 = 書いたワールド位置のハッシュ(格子がカメラに付いて動いても同じ木は同じ値。メッシュとインポスタも同じ位置 = 同じ値)。

### 3.3 露出
- 今のフレームの自動露出はマテリアルを評価した結果(SceneColor)から求めるので、マテリアルからは**前フレームの確定値**を読む。初回・カメラカット・
  Manual への切替では Manual 値。ローカル露出は含まない(単一の値では相殺できない)。Tonemap は今のフレームの値を掛けるので、完全な相殺にはならない(近似と明記)。

**O4 の実装(2026-10-09)**: 常駐の自動露出の状態バッファ(`ViewportHistory::autoExposure.exposure`。描画時点では前フレームの確定値)の SRV を渡し、
`ResolveExposure`(Tonemap と同じ解決)で読む。宣言なしの bindless 読み = スプライト(EffectNode)・DebugSpheres と同じ扱い。
- ラスタ・水・粒子: ビュー定数 `PerView.exposureStateSrvPlusOne`(0 = 無し。既定のゼロ初期化を「無し」にするため +1)と `manualExposure`(0 = 1)。
  ViewportRenderer が詰める(ポストプロセスを今フレームの設定で解決してから = リゾルブ・Tonemap と同じ設定)。
- VisBuffer リゾルブ: リゾルブの定数(`VisBufferResolvePass::SetViewExposure`。GBufferNode が今フレームの設定から詰める)。
- Manual の view は状態を使わない(状態バッファには前の Auto の値が残っている)。影の段・焼き・マスクは 1。
- 初回・カメラカット(履歴世代が変わった)・適応のやり直し待ちは状態を使わず Manual の値(`ViewportHistory::AutoExposureStateUsableFor`。
  ビュー定数とリゾルブで同じ判定。やり直しはマテリアルより後の Exposure ノードで起きるので世代は自分で比べる)。
- ラスタの push 定数(`MeshPushConstants`)は 128B(float3 の範囲 2 本 + 種 + 末尾の詰め物。cbuffer の総サイズを 16B の倍数に保つ約束)。

### 3.4 経路ごとの対応
| 経路 | 行列・位置・逆変換 | 範囲 | 乱数 | 露出 |
|---|---|---|---|---|
| ラスタ(G-Buffer・半透明・影・距離) | push 定数 | メッシュの記録(push 定数の番号) | 行列の欄 | ビュー定数(影は無し = 1) |
| VisBuffer リゾルブ | 記録の列 | メッシュの記録(インスタンス記録の番号) | 列の w | 同上 |
| VisBuffer マスク(PS) | **当面は使えない**(PS がエンジンの定数を読まない凍結の契約。primitive 属性を足すまで) | 同 | 同 | 同 |
| WPO(頂点段) | push 定数(WPO のメッシュは VisBuffer に入らない = `MeshletPathSupported` が除外。VisBuffer での WPO は別作業) | 同上 | 同上 | 無し |
| 水 | push 定数 | 0 | 0 | ビュー定数 |
| 粒子 | 単位行列・原点 0 | 0 | 0 | ビュー定数 |
| RT のヒット面の焼き | 中立(単位行列・0)= 近似。cook の印と警告に足す(O1 は `SurfaceContextReads` の残りの bit7 を「オブジェクトの文脈を読む」1 つに使い、product の版を変えない。種類を分ける必要が出たら 16bit へ広げる) | 0 | 0 | 1 |

### 3.5 微分
- オブジェクト空間の位置の微分は、位置の微分(VisBuffer は解析的)を `A⁻¹` で変換して ctx に置く(アフィンなので正確)。範囲で割る正規化は
  定数倍なので微分も同じ倍率。テクスチャの座標に使ったときの扱いは World Position と同じ(UV 以外の座標は暗黙微分 = 既知の制限)。

## 4. 検証
- 往復変換(非一様・負スケール・せん断)と、ゼロスケールの規定値。
- 範囲: 植生・頂点属性と同時に持つメッシュ、スキン、ストリーミングの差し替え。
- 乱数: 移動・個体の追加削除・散布タイルの移動・メッシュ / インポスタの切替で不変。ラスタと VisBuffer で一致。
- 壊すと落ちること(乱数を 0 固定・範囲の参照先を誤る・逆行列を転置する)。

## 5. 段取り
| 段 | 内容 |
|---|---|
| O1 | Object Position / Transform(行列だけで済むもの。データを足さない)。ラスタ・VisBuffer リゾルブ・WPO・水・粒子・焼き。**実装済み(2026-10-09)** |
| M1 / M2 | メッシュごとの GPU 記録の表(§3.1。M1 = 境界とインスタンス記録の複製、M2 = 頂点バッファのヘッダ)。**M1 実装済み(2026-10-09)** |
| O2 | Object Bounds(M1 の表の AABB を読む)。ラスタは描画ごとの push 定数(`MeshPushConstants` 96B → 128B)。**実装済み(2026-10-09)** |
| O3 | Per-Instance Random(§3.2 の実装)。**実装済み(2026-10-09)** |
| O4 | Exposure(前フレームの確定値。§3.3 の実装)。**実装済み(2026-10-09)** |
| O5 | VisBuffer マスクの PS へ primitive 属性で渡す |

### O1 の実装条件(Codex 相談 2 巡目)
- マスクの式(alphaTestPasses)では Object Position / Transform を cook で拒否する(Masked は VisBuffer マスクの PS も焼くので、経路で許可を変えない)。
  Masked の Base Color など、マスク以外での使用は許す。
- SurfaceContext と VertexContext を別々に充填する(焼き・粒子・水を含め未初期化を残さない)。スキンの逆変換はモデル行列の逆であり、ボーン変形を
  戻すものではない。
- 特異の判定は「行列式 ÷ 3 列の長さの積」(向きに依らない無次元の量)で行い、小さい / 大きい一様スケールを特異と誤らない。テストで分ける。
- 微分を ctx に足しても、UV 以外の座標でのテクスチャの暗黙微分の問題(室内表現のミップ)は解決したと扱わない。
