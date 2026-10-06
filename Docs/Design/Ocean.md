# Ocean(FFT 海洋)設計 — M2(水パス forward+ / 3 カスケード / foam クリップマップ)

真実(実装済みの契約)。骨格 = **FFT スペクトル(Tessendorf 型)× 四分木タイル meshlet**。2020 年代の AAA(Horizon FW / CoD MWII /
GoW Ragnarök / Skull and Bones)と同じ構成で、Terrain M1 の「ノード = 通常 meshlet インスタンス + GPU 生成 16B 頂点
(`vertexBufferOverrideSrv`)」を雛形にする。WPO(マテリアル頂点変位)は meshlet 経路でレガシー描画へ落ちるため不採用。
**表示保証は `r.VisBuffer 1` のみ**(ユーザー決定 2026-08-30。`r.VisBuffer 0` では既定 PSO の外見で格子が出るだけ)。

## 0. 共通基盤への変更
- `MeshFeature::CollectDrawPackets`: レガシー補助パス(selection/wireframe/velocity、`r.VisBuffer 0` の G-Buffer/shadow)の
  `vertexBufferSrv` が `vertexBufferOverrideSrv` を見る(1 行)。これが無いと選択アウトライン/wireframe がダミー頂点で出ない。Terrain にも効く。
- `Private/Resources/GridTopology.h` `BuildGridTopology(spacing, minY, maxY, xzPad)`: Terrain の共有トポロジ生成を抽出。Ocean は xz 方向にも
  横変位ぶん(`xzPad`)膨らんだ bounds/meshlet 球で作る。
- `UiRenderer`: `renderGraph.Compile()` の直前に `GpuUploadManager::Flush()`。**グラフ構築中に積んだ転送**(Ocean/Terrain のノード量子化
  ヘッダ・Ocean の毎フレーム params・トポロジ VB/IB)を同フレームの描画へ届ける(EngineLoop の Flush は構築前 = それだけだと 1 フレーム
  遅着し、新規ノードが 1 フレーム潰れる・スロット再利用が旧量子化範囲で復号される)。
- `GpuUploadManager`: コピー後の finalAccess に `SrvPixel` を含む(VisBuffer リゾルブは PS で頂点を vertex-pull、Ocean params も PS 読み)。

## 1. 固定仕様
- スペクトル: **JONSWAP × 周波数依存の方向分布**を k 格子の分散 `Ph(k) = S(ω) D(θ,ω) (dω/dk) / |k| · Δk²` に変換。式は `ZnRenderer/OceanSpectrum.h`(C++)と
  `Passes/OceanSpectrum.slang`(GPU)で同一。方向分布(2026-09-05。旧 cos² は周波数非依存で「方向のない海」になっていた)=
  `D = Q(s) cos^{2s}((θ−θw)/2)`、s は Hasselmann 1980 型(ω≤ωp: 6.97(ω/ωp)^4.06 / ω>ωp: 9.77(ω/ωp)^{−2.33−1.45(Uωp/g−1.17)})
  + うねり項 `16 tanh(ωp/ω) swell²`(Horvath 2015)。Q(s) は lnΓ(Stirling)で正規化(∫D dθ = 1。テストで数値積分検証)。
  **swell**(0..1、OceanComponent `_swell` / 風プリセット)= 長波ほど風下に揃う(うねりの筋)、短波は乱れて残る(風波)。
  H0 入力 = N / seed / patchLength / windSpeed / windDir / fetch / swell / **kMin/kMax(帯域窓)**
  (**いずれかの変更で H0 再生成**)。amplitude(A)と choppiness(λ)は Finalize で掛ける(H0 不変)。乱数 = 決定的 hash + Box-Muller。
  **波高の正規化(2026-09-15)**: h0 = ξ·√Ph·**1/2**(`kOceanInitialAmplitudeScale`。ξ は実部/虚部独立の標準正規)。時間合成
  h̃ = h0(k)e^{-iφ} + conj(h0(-k))e^{+iφ} の実信号分散は 4c²ΣPh なので、c = 1/2 で **分散 = ΣPh = m0(Hs = 4√m0)= 設計値どおり**。
  旧 1/√2 は分散 2 倍 = Hs √2 倍(うねり設計 1.2m が 1.7m)で、振幅上限・傾き分散表も 2 倍に合わせていた(全て物理値へ修正。
  `OceanSpectrum.SynthesizedHeightVarianceMatchesSpectrumMoment` が CPU 再現 + Parseval で検証)。**amplitude 1 = 物理値が基準**
  で、風プリセットは全段 amplitude 1(波高は風速/フェッチが決める)。迫力は演出プリセット **Dramatic**(Moderate × 波高/横変位 √2
  = 修正前の見た目。末尾追加なので保存済みの index は不変)で強める。
- **4 スペクトルカスケード**(`OceanSimulation::CascadeSpectrum`): L0 = patchLength、L1 = L0/4.13、L2 = L0/16.9、**L3 = L0×4.73(うねり。
  2026-09-05 追加。λ ≥ L0/2 = 128m の帯域。旧 3 本では λ > 256m が 1 パッチ 1 周期未満で周期性が見え、Storm(λp ≈ 200m)や うねり成分が
  載らなかった)**(**非整数比**でタイル周期の整列を防ぐ)。帯域は**ハード分割**(境界 λ = L0/2、L0/12 ≈ 21m、L0/60 ≈ 4.3m、カスケード 2 の
  上限 = 自身の Nyquist × 0.9)= 同一 k で複数カスケードがエネルギーを持たない(クロスフェード不要・エネルギー保存はテストで厳密検証)。
  seed もカスケードごとにずらす。
- **うねり成分**(`OceanSwellVariance`。風波 JONSWAP と独立に加算): S_s(ω) = (Hs²/16)·N(ω; ωs, 0.08ωs)、Hs = 1.2m × swell、
  λs = `_swellWavelengthMeters`(既定 200m ≈ 周期 11s)、方向 = 風向 + `_swellDirectionOffsetDegrees`(既定 25°。交差する波列)周りの cos^{60}(θ/2)。
  振幅上限・傾き分散表は合計(`OceanTotalVariance`)で見積もる。
- N = 128 / 256 / 512(`OceanSimulation::SanitizeResolution`。変更 = テクスチャ再生成 → H0 dirty → `TextureGeneration` 更新。N は全カスケード共通)。
- FFT 実信号(カスケードごと): 2 実信号 1 複素パッキング(全て Hermitian = IFFT 後 real/imag 直読み。k=0 と Nyquist 行は k 乗数を 0 固定):
  `z0 = h + i·Dx`、`z1 = Dz + i·∂Dx/∂z`(非回転場なので ∂Dx/∂z = ∂Dz/∂x)、`z2 = ∂h/∂x + i·∂h/∂z`、`z3 = ∂Dx/∂x + i·∂Dz/∂z`、
  全カスケード `z4 = ∂Dx/∂t + i·∂Dz/∂t`(foam 移流用の表面水平速度。合成して使う)。**微分は全てスペクトル厳密**(有限差分の sinc 減衰なし)。
- **符号規約(2026-09-04 監査で確定)**: 逆 FFT は e^{+ik·x} 合成。時間発展は `h = h0(k)e^{-iωt} + conj(h0(-k))e^{+iωt}`
  (h0 項の位相 k·x−ωt = +k へ進む。cos² は風下 k にだけエネルギーを置くので、旧 `e^{+iωt}` では**波が風上へ進んでいた**)。
  位相は per-texel の累積テクスチャ(`OceanPhase` R32F。φ += ω·dt、2π 折返し。reset = H0 再生成/ジャンプ >10s)で
  fp32 の ω·t 桁落ちを防ぐ。横変位は `D̂ = -i k̂ ĥ` が e^{+ik·x} 合成では D = +A sin(kx)(波頭から離れる = 谷が尖る)
  になるので Finalize/VelocityFinalize で **λ の符号を反転**(J < 1 が波頭 = 泡が波頭に出る。旧実装は谷に出ていた)。
- 逆 FFT: radix-2 **Stockham**、1 グループ = 1 行(列)、groupshared 2 面 × 512 複素、`numthreads(256)`、実行時 N(バリアント無し)。
  正規化なし・符号 +。`(-1)^(x+y)` の符号補正は Finalize。
- 出力(永続、bindless。カスケードごと): `displacement` RGBA16F mip 0..log2(N)−1 = (Dx·λ, h·A, Dz·λ, ∂Dx/∂z·λ)、
  `derivs` RGBA16F mip 同 = (∂h/∂x·A, ∂h/∂z·A, ∂Dx/∂x·λ, ∂Dz/∂z·λ)。mip は 2×2 平均 CS(SPD は RAW view 制約があるので使わない)。
- **foam(白波)= 移流付き時間蓄積**(`Passes/OceanFoam.slang`。**ワールド固定クリップマップ** 2048² R16F ping-pong + mip、
  辺長 2048m・テクセル 1m、origin はテクセル整列でカメラ追従。テクセル→ワールドはトロイダル = uv は `world / coverage`(wrap)
  なので窓が動いても既存テクセルは同じワールド位置を保ち、窓に入ったテクセルだけ履歴なし):
  毎フレーム (1) セミラグランジュ移流(z4 の表面速度で後退追跡。前フレーム窓の内側だけ履歴あり)(2) exp2 減衰(半減期 ≈ 3s)
  (3) source = `pow(saturate((thr − J)/soft), 3)`(**J は 3 カスケードの合成勾配から** `J = (1+Σdxx)(1+Σdzz) − (Σdxz)²`)
  × crest 重み。**周期ドメインにしない理由**: L1/L2 は L0 と非整数比なので合成 J は L0 周期ではなく、L0 周期テクスチャに
  蓄積すると原点タイル以外で泡が砕波位置と無相関になる(2026-09-02 監査)。窓の外(≥ 512m)と履歴なしは PS が同じ J 式の
  **瞬時値**(平衡値 ×16.5 にスケール)へフォールバックし、窓の縁 25%(≈ 512m)で `max(蓄積, 瞬時)` → 瞬時へブレンド
  (5% だと 500m 前後に泡の質感が変わるリングが見えた)。リセット = 解像度/スペクトル変更のみ。
  **時間停止(dt ≤ 0)は履歴を保持**(dt = 0 で移流 0・減衰 1・source 0)、ヒッチは dt を 0.1s にクランプ。
- メッシュ(2026-09-16 改訂): 共有トポロジ 64 meshlet/ノード(9×9 頂点パッチ、**全 LOD 64 quad/辺** = 8,192 三角形)。
  **LOD0 辺 = patchLength × 64/256(既定 64m)= 頂点間隔 patchLength/256**(近景の細かさは旧 256 quad/辺と同じ)。
  画面上の密度は格子ではなく **cut の分割距離**で決める: 定常 cut のノードは最近点距離 ≈ 辺長 × s なので 1 quad の投影
  ≈ K/(64·s) px(K = ビューポート高さ/2 × 射影 m11)。`r.Ocean.MeshPixelsPerQuad`(既定 16px)が目標になる s を
  コンポーネントの lodDistanceScale に掛ける(`OceanFeature::SetScreenDensity` / `ScreenDensityLodScale`。パースペクティブ view
  だけが sticky に更新)。cut と連続 LOD の距離基準が同じ s を使うので共有境界の規則(2:1)はそのまま成立する。
  旧実装は全 LOD 256 quad/辺 × 8 段で 1 quad ≈ 2〜3px・定常 1,600 万三角形だった(LOD ごとに格子を変える案は境界の
  吸着を 2^k:1 へ一般化し分割時の形のポップも要るため、段を 2 つ足して格子を揃える形にした)。
  読む mip = **lod + log2(頂点間隔(lod0)·N/L)**(頂点間隔 = texel 間隔になる mip は N 依存。N=256 で mip=lod)、
  最終 mip(2×2)でクランプ。LOD9(root)= 128×patchLength(32km)。**有限被覆**: カメラ XZ を root 辺長でスナップした格子上に root 3×3(96km 四方)。cut を駆動するカメラは **sticky hint**(パースペクティブ view だけが `SetCameraHint`。正射影=エディタ軸ペイン(m[11]==0 判定)は更新しない)で、UpdateLod→AddPasses の対がどの view が先頭でも同一グラフ内で保たれる。
- ノードキー = **世界格子の絶対座標**(lod, gx, gz)(`OceanCut.h`)。再配置してもキーは変わらず VB スロットが再利用される。FFT 位相は
  `worldXZ / patchLength` なので再配置で波は動かない。予算 `kMaxActiveNodes = 384`(10 段・予算なしの実測: s 1.0 = 225 / 1.25 = 321 / 1.5 = 417 /
  2.0 = 516。既定 16px は 1080p/60° で s ≈ 0.91 = 117 ノード・96 万三角形、4K は s ≈ 1.83 で予算 384 に頭打ち(310 万三角形)
  = LOD0 の到達距離が縮む。
  VB プール最大 ≈ 32MB・実使用は cut ぶんだけ遅延確保)。cut = **restricted quadtree**: 分割の前提条件として
  4 隣接のカバーを先に(再帰的・予算込みで)割る → **予算がどこで尽きても隣接 LOD 差 ≤1 とノード非破棄(穴なし)が不変条件**
  (旧「距離分割 → 事後修復」は予算飽和時に修復が置き去りになり、実測 97% のカメラ位置で差 2〜3 の吸着不能な亀裂が残った)。
  複数 view / probe は同じ cut(フレームグローバル契約)。
- transform: entity の **Y だけ海面高度**。XZ/回転/スケールは無視(位相原点 = 世界原点)。1 世界 1 個(2 個目の `Acquire` は無効 handle + warning)。
- **共有境界の一致(2026-09-15 改訂)**: 隣接ノードの共有頂点は**ワールド位置でビット一致**する(`OceanVertexGen.slang` 冒頭)。
  頂点を共有するノードのうち最も粗い LOD = lod + δ(δ = 辺 `edgeLodDelta` 0/1・角 `cornerLodDelta` 0..2。restricted quadtree は
  4 隣接しか制約しないので、斜めにだけ接する角は 2 段粗くなり得る = 旧実装が「角 1 点の不一致を許容」していた箇所)。境界頂点は
  どのノードでも δ 基準で (1) mip 下限 = lod + δ、(2) 位置を **lod + δ の量子化格子**へセル角基準で丸めてから自ノードへ戻す、
  (3) 1 段粗い辺の奇数頂点(T 字)は両隣の中点。(2) の前提 = **LOD0 辺長を root の量子化ステップ(2 冪)の倍数へ揃える**
  (`ComputeNodeUnitSize`。patchLength 256 等は不変)→ ノード原点が全 LOD のステップの倍数 = 量子化格子がワールドで共通。
  連続 LOD の距離もワールド座標から測る(ノードローカルのカメラを CPU で引くと原点ごとに丸めが変わる)。
  旧実装の不一致(2026-09-15 監査): LOD ごとに量子化ステップと原点オフセットが違うので、同じ高さが片側 7.8mm / 片側 15.6mm 格子に
  丸まっていた。**T 字の奇数頂点**(粗い側に頂点が無い)と、ラスタライズの T 字ジャンクションは原理的に残る。
  検証 = `OceanFeatureTest.SharedBoundaryVerticesMatchBitwiseAcrossNodesAndFarEpochs`(全ノードの VB を読み戻し、VS と同じ
  float 演算の共有頂点を High / Low の世代外 / cut 変化フレームで比較)。
- **geomorph = 連続 LOD**: 頂点が読む mip は**カメラ距離だけの連続関数** `m(d) = log2(d/(lod0Size·lodScale))` を
  ノード LOD で下限クランプしたもの `max(lod + snap, m(d)) + mipBias_c`(snap = 辺吸着の +1)。同じワールド点を共有する
  2 ノードは常に同じ mip を読む(証明は `OceanVertexGen.slang` 冒頭): 距離分割で残った粗いノードは最近点距離 ≥ size·s
  なので全頂点で m(d) ≥ lod、分割の瞬間も同じ = **共有辺の一致・分割ポップなしが lodScale に依らず成立**。
  旧実装(ノード基準の距離比 [1.15,1.85] の線形 morph)は粗い側の共有辺頂点が距離比 > 1.15(AABB 最近点で割るため頂点距離は
  対角線ぶん大きい)になり、既定 lodScale 1 で共有辺の 76% が不一致だった(2026-09-02 監査。純関数シミュレーションで 0 に確認)。
- **velocity(TAA motion vector)**: LOD ≤ kVelocityLodMax(4 = patchLength×4 まで。旧 LOD2 と同距離)のノードは VB を **ping-pong**(2 枚目は遅延確保・上限
  kMaxVelocitySlots=128 ≈ +11MB)し、前フレーム側を `MeshFeature::SetVertexBufferOverridePrev` へ渡す。meshlet velocity MS が
  スキンの prev VB と同機構で prev 位置を読む(MeshletScene: overridePrevVertexSrv ≠ 0 = Moved フラグ)。遠景はカメラ再投影で足りる。
- **水平線スカート**: 96km 被覆の外側を 1 枚の巨大平板(patchLength×8192 ≈ 2097km、mip 最終段 ≈ 平坦)で埋める。実ノードとの
  z-fight 回避に海面 −(heightBound+1m)へ下げる(波の最下点より下 = 交差しない。被覆端の段差は ≥48km 先でサブピクセル)。
  origin は root 辺長スナップでカメラ追従(スカート辺長は root の 64 倍 = スナップ整合。内容はワールド固定 uv なので再センタは不可視)。
  VB スロットはノード予算 +1(kSlotCapacity)。**半透明ソート**: スカートはカメラを内包するので bounds 中心の自動深度では
  「最も手前」に化け、ノードの上へ描かれて root 格子角の視線深度を境に平板へ切り替わる境界線が出た(2026-09-03)。
  `MeshFeature::SetTranslucentSortDepth(+∞)` で常に最初に描く(ノードが上書き)。
- bounds/量子化: ノード AABB = [−Dmax, size+Dmax] × [−Hmax, Hmax] × [−Dmax, size+Dmax]。Hmax/Dmax = `EstimateOceanAmplitudeBounds`(分散積分の
  **6σ**。4σ だと N² 標本の場全体で毎フレーム数テクセルが超過し int16 クランプで波頭が平坦化する。量子化ステップは 0.1mm 級のまま)
  × amplitude/choppiness。トポロジは bounds/patchLength が変わると作り直す(全ノード解放 → 次 cut で再取得)。
  ノード辺長は patchLength そのままではなく **量子化格子へ整合した LOD0 辺長 × 2^lod**(`OceanFeature::NodeSizeMeters`。スカート辺長も同じ単位)。
- シェーディング(不透明 G-Buffer): 深海色・roughness 0.05・metallic 0、foam で白/roughness 0.6。反射 = 既存 SSR/IBL。**屈折・水中フォグは M2**。
- **照明の整合(2026-09-02)**:
  - **太陽の大気透過率**: `SkyAtmosphereFeature::ComputeSunTransmittance`(CPU。GPU 透過率 LUT と同式の 40 サンプル積分・
    地平線 ±0.5° でフェード)をフレーム頭に 1 回計算し、海洋ヘッダ(`sunTransmittance`)と不透明ライティング
    (`LightingPassConstants.sunTransmittance`。先頭 = 太陽のみ)の太陽項に掛ける。スカイ大気なし/HDR キューブ環境は 1。
    雲は従来どおり自前で LUT を引く。これが無いと夕日でも太陽が白いままだった。
  - **未解像傾き分散 → 有効 roughness**: `EstimateOceanSlopeResidual`(C++)がカスケードごとに「mip m の box 平均で失われる
    ∂h の分散」表(10 段。A² 込み)を作り、ヘッダの `slopeResidual[3×10]` へ。PS は SampleGrad が選ぶ mip
    (`log2(テクセル/ピクセル)`)で表を引き、`α² += 2σ²`(Beckmann 対応)で roughness に畳む = 遠景で mip 平均が法線を
    平坦化したぶんがマイクロファセットへ移り、太陽の道が距離で自然に広がる・スパークルが消える(LEAN/Toksvig 相当。
    旧 `farRoughnessBoost` 定数は廃止)。
  - 水体へ入る放射照度は天頂固定ではなく面法線で SH を評価(`EvaluateWaterSkyIrradiance(N)`)。
  - SingleLayerWater の Foam Roughness ピンが実際に効く(`lerp(roughness, foamRoughness, coverage)` を本体で行う)。
  - `r.Ocean.DebugView 3` = (有効 roughness, SSR 重み, 傾き分散×20)。
  - **監査修正(2026-09-04)**: 反射の Fresnel は split-sum の方向アルベド(F0·A+B)だけを掛ける(以前は Schlick を
    二重に掛け、正面の反射が 50 倍暗かった)。深度コピーは点サンプル(bilinear は空/物体のシルエットで偽の中間深度)。
    正射影ビューは `orthoFar/orthoRange` で線形深度を復元し SSR は無効。頂点接線の handedness は −1
    (uv = ノードローカル XZ の右手系整合)。foam 下の法線は forward も 0.6 だけ平らへ寄せる(resolve と一致)。
    傾き分散 → α² は 2 軸合計をそのまま足す(Beckmann α² = 2σ²_axis = σ²_total)。
- 未変位座標の復元: 頂点 uv(half2)= **ノードローカル [0,1]²**(世界 XZ を half に入れると 12km で 8m 誤差)。リゾルブは `paramOffset` →
  **VB スロット別 32B ブロック**(`WaterSlotParamsGpu{slot, paramsSrv, magic}`。スロット生成時に 1 回 `RegisterBlock` = append-only と両立。
  シェーダ側の定義 `WaterSlotParams` / `kOceanSlotMagic` は `WaterShading.slang` の 1 か所 = forward・テンプレート・リゾルブ・川が共有。
  magic 不一致は forward もリゾルブも診断マゼンタ。リゾルブでは画素ごとに読んだ値なので、水の参照解決は常に `nonuniform`)→
  **`OceanParams` raw バッファ**(**グラフごとに upload**。`WaterShadingHeaderGpu` 320B + `OceanSlotGpu[kMaxActiveNodes]` 16B)→ `未変位XZ = origin + uv·size`。
  FFT/頂点生成はフレーム最初のグラフだけだが、ヘッダはビュー依存値(シーンコピー SRV・near)を含むので各ペインのグラフが
  自分の入力で上書きする(upload は Compile 直前に flush = 先行グラフの描画の後に届く)= **複数ペインが各自のコピーを読む**。
- Debug: `r.Ocean.DebugView`(0 通常 / 1 変位 / 2 normalFoam / 3 roughness·SSR·傾き分散)はリゾルブ PS 内で baseColor を差し替え(ヘッダ経由)。

## 2. シェーダ(`Engine/Shaders/Private/Passes/`。ShaderBuild が規約発見)
| ファイル | エントリ | 内容 |
|---|---|---|
| `OceanSpectrum.slang` | `CsOceanInitialSpectrum` | H0(k), H0(−k) → RGBA32F(帯域窓 kMin/kMax 込み) |
| | `CsOceanTimeSpectrum` | ω=√(g|k|) の時間発展 → z0..z3(+カスケード 0 は z4 速度)(RG32F) |
| `OceanFft.slang` | `CsOceanIfftRows` / `CsOceanIfftCols` | Stockham 逆 FFT(1 枚 in-place、scratch 経由) |
| | `CsOceanFinalize` / `CsOceanVelocityFinalize` / `CsOceanMip` | 変位+微分 2 枚書き / 速度 RG16F / 2×2 mip |
| `OceanFoam.slang` | `CsOceanFoamSim` / `CsOceanFoamMip` | foam の移流+減衰+source(合成 J)/ R16F mip |
| `OceanVertexGen.slang` | `CsOceanVertexGen` | 共有格子 → 3 カスケード合成 `SampleLevel(wrap, mip=lod+mipBias_c)` → 位置+**解析法線**の辺吸着 → 16B |
| `OceanForward.slang` | `VsOceanWater` / `PsOceanForward` | **水パス(既定)**: VS = 前フレーム VB から velocity。PS: 屈折(シーンコピー+法線オフセット)/ Beer-Lambert 吸収+インスキャッタ / Fresnel×(**SSR**(深度コピーに 24 歩 + 二分探索 4 回。粗い面と画面端はフェード)or スカイ IBL + 太陽 GGX)/ SSS 近似 / foam。premultiplied・alpha=1 |
| `OceanSceneCopy.slang` | `CsOceanSceneCopy` | 不透明シーンカラー/深度 → 永続コピー(屈折の背景。Translucent 直前) |
| `OceanResolve.slang` | `CsOceanResolve` | **不透明フォールバック(r.Ocean.Forward 0)**: VisBuffer リゾルブ(コンピュート)で G-Buffer 書き(マテリアル非対応)。テスト = `OceanResolvePipeline.*` |
| `ZnShaders/Shading/WaterShading.slang` | (module) | 水(海・川)共有: params ヘッダ(544B)`WaterShadingHeader`・`WaterSurfaceSample`・実効粗さ(C++ は `ZnRenderer/WaterShading.h`)。2026-09-29 に Ocean* から改名・分離 |
| `ZnShaders/Shading/OceanShading.slang` | (module) | 海専用: スロット表のレイアウト + FFT の表面評価(合成法線/foam クリップマップ or 瞬時 J/未解像傾き分散)を forward/resolve で共有 |
| `ZnShaders/Shading/WaterMaterial.slang` | (module) | **SingleLayerWater テンプレート**: `ShadeWater`(単層水の骨格)+ `OceanWaterPixelStage<M : IWaterMaterial>`(MaterialCooker が差し込む)。スロット magic('OCEA')不一致 = 診断マゼンタ |

RenderGraph: 永続テクスチャは毎フレーム `ImportTexture`(初回 Undefined → 以降 定常状態)。h0/spectrum/scratch/velocity は `SrvCompute`、
displacement/derivs/foam は **`SrvCompute|SrvNonPixel|SrvPixel`**(`OceanSimulation::kOutputSteadyAccess`)。同じグラフ内で後続のリゾルブ PS が
bindless で読むため、**最後の宣言読み(OceanVertexGen パス。foam も宣言だけ読む)を複合状態で行う**(終端バリアはグラフ末尾なので、これが無いと mid-graph の UAV 状態で読まれる)。
スペクトル一時テクスチャ z0..z3 と scratch は**カスケード直列で使い回す**(write-after-read はグラフがバリアを張る)。foam は ping-pong(今
フレーム書いた側の SRV を `FoamSrv()` が返す)。

## 3. Renderer
- `ZnRenderer/OceanSpectrum.h`: 純関数(JONSWAP / 波数 / 振幅上限 / hash)。
- `ZnRenderer/OceanCut.h` + `Private/Features/OceanCut.cpp`: `ComputeOceanCut` / `ComputeOceanEdgeLodDelta`(純関数・テスト対象)。
- `ZnRenderer/OceanSimulation.h/.cpp`: カスケード別永続テクスチャ(h0/displacement/derivs ×3)+ 共有一時(z0..z3/z4/scratch/velocity)+
  foam ping-pong + PSO 9 本 + `AddPasses(graph, time)`(H0 → 時間発展 → IFFT ×4(+速度)→ Finalize → mip をカスケード直列 → FoamSim → foam mip)。
  振幅上限 = 全カスケード合算。テスト用 `AddIfft2DPasses` / `AddFinalizePasses`(z0..z3 → displacement+derivs)。
- `ZnRenderer/OceanFeature.h/.cpp`(TerrainFeature 同型): `Acquire/SetSettings/SetTransform/SetSelected/Release`、`UpdateLod`(cut 差分。**ApplyCut は解放→取得の 2 フェーズ** = 過渡スロット使用 ≤ |cut| でカメラ大移動でも穴が出ない)、`AddPasses`(FFT → OceanParams upload → **全 active ノードの VertexGen 毎フレーム**)。
  VB スロット = 32B ヘッダ + 82,944×16B ≈ 1.33MB × ≤128。
- 接続: `RenderScene::GetOceanFeature`、`RenderPipeline::CollectDrawLists` で Terrain の直後(`meshletScene->Update` より前)。
  cvar: `r.Ocean`(0/1。**0 = `SetEnabled(false)` で全ノード即解放** = 凍結した海面を残さない)/
  `r.Ocean.Resolution`(0=コンポーネント値 / 128 / 256 / 512。**`SetResolutionOverride` が変化点で設定を再適用** = cvar 単独で効く)/
  `r.Ocean.DebugView` / **`r.Ocean.Forward`(既定 1 = 水パス forward。0 = 不透明 VisBuffer へフォールバック)**。
- **SingleLayerWater マテリアルドメイン(UE の SLW 同形)**: マテリアルエディタで Blend Mode = Single Layer Water を選ぶと
  水用ピン(**Base Color = 散乱色 / Roughness / Normal(FFT 解析法線への摂動)/ Emissive + Absorption / Refraction Strength /
  SSS Strength / Foam Color / Foam Roughness**)が有効になり、cook は `OceanWaterPixelStage<GeneratedMaterial>` の PS を
  forward chunk に焼く(生成 struct は `IWaterMaterial : IMaterial` = evalSurface + evalWaterExtras)。
  `OceanComponent.Material`(`TResourcePtr<ResMaterial>`)で割当て、binder が MaterialBindingCache の結線
  (forward PSO + param block offset)を `OceanSettings.waterPipeline / waterMaterialParamOffset` へ流用
  (offset は毎フレームの OceanParams ヘッダ経由で PS へ。PSO 変化 = ノード再取得)。未設定/未 Ready/非水モード =
  組み込み既定(Passes/OceanForward.slang。ヘッダ既定値で同じ `ShadeWater` を呼ぶ = 二重実装なし)。
  通常メッシュに水マテリアルを貼った場合はスロット magic 不一致で**診断マゼンタ**(bindless 誤参照へ踏み込まない)。
  マテリアルインスタンス(MATI)の override も通常機構のまま効く(水ピンは普通のパラメータ)。
- **アート制御(2026-09-03)**:
  - 出力ピン追加(末尾 = 保存済みグラフのピン index 互換): **Foam Mask**(coverage 乗数。テクスチャで泡を削る/足す)/
    **Specular Scale**(Fresnel F0 0.02 の乗数)/ **Scatter Intensity**(散乱色の乗数)。`WaterMaterialExtras` に同名で追加。
  - **Water Info ノード**(`WaterInfoNode` → `WaterInfoExpr` → `GetWaterInfo().<field>`): Depth(水厚 m)/ Foam(蓄積
    coverage)/ Wave Height(Σh)/ Camera Distance / Sun Elevation / Sun Transmittance / Wave Normal / Slope Variance。
    値は `OceanWaterPixelStage` が evalSurface の前に `static WaterInfo gWaterInfo` へ充填(生成マテリアルは
    同じ翻訳単位で `WaterMaterial` を import するので static global を共有できる。SurfaceContext は汚さない)。
    SingleLayerWater 以外で使うと cook が診断エラー。深さの色グラデーション・時刻(太陽高度/透過率)ごとの色調整・
    泡の削りはこのノードと通常の数学ノードで組む(UE の SingleLayerWater と同じ分業)。
  - **風プリセット**: `OceanComponent.WindPreset`(0 Custom / 1 Calm / 2 Breeze / 3 Moderate / 4 Fresh / 5 Storm =
    `kOceanWindPresets`)。0 以外なら風速/フェッチ/振幅/choppiness/泡しきい値をプリセットで埋める(binder が適用。
    個別値は保持)。`FoamRoughness` もコンポーネント化(組み込み既定水面用)。
- **水パス(2026-09-04。AAA 準拠 = 準不透明 forward+)**: ノードのバインディングは `water=true + forwardPipeline`
  (`MaterialVertexPath::WaterForward` = **深度書き Greater + RT0 SceneColorHdr + RT1 velocity R16G16F**・ブレンドなし)。
  MeshFeature は `DrawListTags::Water` へ提出し(GBuffer/meshlet/シャドウ/Translucent 非提出)、`RenderPipeline::AddWaterPass`
  (スカイ/雲の後・半透明の前)が描く。パスの b2 = 遅延ライティングと同じ `LightingPassConstants`(CSM 4 段 + SDSM フィット /
  スポット・ポイントシャドウ / 雲影 / クラスタライトリスト / 太陽透過率)で、PS は共有モジュール
  `ZnShaders.Shading.SceneLighting`(DeferredLighting.slang から切り出した ComputeSunShadow / SampleCloudShadow /
  ComputeClusterIndex / ShadePointLight / ShadeSpotLight)を不透明と同じコードで呼ぶ = 水面に太陽の影・雲影・
  ポイント/スポットライトが不透明と同じ品質で乗る。
  **velocity**: `AddVelocityPass` を水パスの前へ移し(TAA 無効でも水があれば作る)、水専用 VS(`VsOceanWater`)が
  push 定数 `gPrevVertexBufferIndex`(ping-pong VB の前フレーム側。MeshFeature が `overridePrevVertexSrv` を載せる)から
  前フレーム頂点を pull して `curClip(un-jitter) − prevClip(prevViewProj)` を RT1 へ書く(MeshVelocity と同じ規約)。
  ping-pong は LOD ≤ kVelocityLodMax(2)のみ(遠景は頂点間隔 ≥ 8m でカメラ再投影との差がサブピクセル)。
  屈折の背景 = **不透明シーンの永続コピー**(`EnsureOceanSceneCopy`)を水パス直前の CS が書く。太陽/スカイ IBL は永続 SRV を
  OceanParams ヘッダ経由で読む。切替(`SetTranslucentEnabled`)は全ノード再取得。
  反射階層は遅延と同じ `EvaluateAmbientIbl`(SceneLighting 共有)= スカイ → ローカル反射プローブ(ペインターズ)→ SSR 最上層。
  **環境光(2026-10-02)**: 拡散の基底も遅延と同じ `EvaluateAmbientDiffuseBase` = GI プローブボリューム(gi.bakevolume。WaterNode が
  `Optional<ProbeBakeProduct>` で b2 へ充填)→ 空 SH → **0**。水専用の定数環境光は持たない(空も GI も無い暗所で水だけ青く光らない。
  一定の環境光が要るならシーン側のスカイライトで与える)。基底が返す空可視率と GI の重みを `EvaluateAmbientIbl` へ渡す(屋根の下で
  空の鏡面が減り、反射プローブの SH が GI を上書きしない)。合成後の拡散放射照度を水体の散乱と泡の両方に使う。鏡面の基底は空の
  プリフィルタ、無ければ 0(拡散の SH を鏡面の代わりにしない)。ヘッダの旧 `skyShSrv` は予約欄(`reserved0`。544B 維持)。
  テスト = `WaterAmbientPipeline.*`(暗所で水が黒い / 屋根の下で GI ベイク後に拡散と空の鏡面が暗くなる。後者は DXR 対応機のみ)。
  **大気/霧の経路整合(2026-09-15)**: シーンコピーは不透明合成後(スカイ AP + VolumetricFog 済み)で、水面は最後にカメラ → 水面の
  AP/Fog を自分で掛ける。コピーをそのまま読むと屈折・SSR の背景だけ二重に濁るため、`WaterSceneColorWithTrailingAtmosphere` が
  カメラ側 t1 = t_B − keepLength まで AP/Fog を逆算で外す(前方積分の分解により B で終わる keepLength 区間の散乱だけが残る)。
  屈折 = keepLength 0(水中に空気区間なし)、SSR = |水面 P − 交点 H|(P→H を H で終わる視線末尾区間で近似。高さフォグは P 側をやや
  薄く見積もる)。逆算の透過率下限 0.05・空(depth 0)は対象外。ワールド固定のフォグ格子等で任意区間を引けるようになったら差し替える。
  泡はローカルライトの拡散放射照度(`localIrradiance`)も受ける。foam 移流は 3 カスケード合成の表面速度。
  **制約**: ピッキングは水パスより前に走るので水面は拾えない(Picking 提出は抑止)。RT 反射は未対応。シーンコピーはパイプライン(=ビューポート)単位で、ヘッダはグラフごとに
  upload するので各ペイン(窓別)が自分のコピーを読む(同一ウィンドウ内の複数 viewport は最後の view のコピーになる)。
- RT: `RayTracingScene` は override インスタンスをスキップ(既存)。

## 4. 結線
- `Engine/Components/OceanComponent.h`(`RequireComponent = TransformComponent`。アセット無し): `_windSpeed`(8)/`_windDirectionDegrees`/`_fetchKm`(100)/
  `_amplitude`(1)/`_choppiness`(1)/`_patchLengthMeters`(256)/`_resolution`(256)/`_seed`/`_foamThreshold`(0.8)/`_lodDistanceScale`/`_deepColorRGB`/`_roughness`/
  `_foamRoughness`(0.6)/`_windPreset`(0 = Custom)。
- `RenderSceneBinder::SyncOcean`(`Kind::Ocean`): コンポーネント値 → `OceanSettings` → `OceanFeature::Acquire/SetSettings/SetTransform`。pickingId は entity 単位。
  選択アウトラインはノード instance へ伝播。

## 5. 制限と次
- **済(2026-09-01)**: 3 スペクトルカスケード / foam 移流蓄積 / スペクトル厳密勾配 / geomorph / velocity(不透明経路)/
  水平線スカート / **M2: 半透明 forward = 屈折(シーンコピー)+ Beer-Lambert 吸収 + forward lit(太陽 GGX+スカイ IBL)+ SSS 近似**
  (`r.Ocean.Forward`。0 で旧不透明経路へフォールバック可)。
- RT 非対応。1 世界 1 個。全ビューが正射影のフレームでは cut が前フレームのまま。
- **済(2026-09-02)**: 太陽の大気透過率(海+不透明)/ 未解像傾き分散 → 有効 roughness / 水面 SSR / foam ワールド固定
  クリップマップ / 連続 LOD(共有辺一致・分割ポップなし)/ ヘッダのグラフごと upload(複数ペイン)/ 時間停止で foam 保持。
- **済(2026-09-04 AAA 準拠)**: 水パス(深度 + velocity MRT)/ CSM 影・雲影・クラスタライトの共有モジュール化 / 太陽透過率を
  海面高度で評価。
- **GPU 実測(2026-09-06。`OceanFeatureTest.DISABLED_MeasureFrameCostByResolutionAndQuality`(opt-in) = RenderGraphProfiler のパス別 GPU 時間。Profile・実 GPU)**:
  | 構成 | GPU 合計 | 主項 |
  |---|---|---|
  | N=128・全 126 ノード生成 | 2.28ms | VertexGen 1.63(≈13µs/ノード = 10.4M 頂点/163MiB 書き)・MipChain 0.11 |
  | N=128・60° 錐台(47 ノード) | 1.09ms | VertexGen 0.52 |
  | N=512・60° 錐台 | 1.70ms | IFFT 0.53・VertexGen 0.49・Finalize 0.13・TimeSpectrum 0.12・Foam 0.13・MipChain 0.12 |
  | N=512・Low(31 ノード) | 1.17ms | |
  設定変更の CPU 停止(振幅上限+傾き分散表): N=512 で 25ms(旧 2 関数走査 → `EstimateOceanSpectrumStatistics` 1 パス・軸別 sinc 表)。
  **削減済**: mip 生成を 1 dispatch 5 段(`CsOceanMipChain`。64 dispatch → 8〜16。0.27→0.10ms)/ 頂点生成は最終 mip に達したカスケードを
  スキップ。**残る主項と次の手**: (1) VertexGen = 頂点数そのもの(全 LOD が 256² 頂点。遠景 LOD ≥ 4 を 128²/64² に落とすと ~40% 減。
  辺吸着・連続 LOD の密度差対応が要る)、(2) N=512 の IFFT 0.5ms(うねりカスケードは 128 で足りる = カスケード別 N。z4 速度は
  カスケード 2/3 で省略可)。PL_Sponza の `_resolution` 1152→512 は過剰で、256 で細波テクセル 6cm。**水面 PS は未計測**(stats.GPU で見る)。
- **済(2026-09-16 水面パスの性能調査)**: ベンチ `OceanPerformance.DISABLED_SteadyStateWaterCost`(フルパイプライン・検証レイヤ無効・
  構成交互 5 反復の中央値。`--gtest_also_run_disabled_tests`)。**Water パスは画素比例**(空だけ 0.07ms / 540p で約 1/3)。
  **真因 = 未解像傾き分散の表引き**: `OceanSlopeResidual` がヘッダ struct(544B を画素ごとに `Load<T>`)の `float4[10]` 配列を
  動的 index で引いていた = 呼び出しごとに配列が実体化。表を params バッファから 4 語直読み(オフセット 224/384 = C++ の
  static_assert)に変えて **1080p 全面水面 6.76ms → 0.98ms / 水平線構図 5.27ms → 0.81ms**(フレーム 9.5 → 3.7ms)。
  修正後の内訳(全面水面・基準 0.98ms、要素を 1 つ止めた差): SSR(Hi-Z)0.22 + Hi-Z 生成 0.06 / カスケード 1..3 の SampleGrad 0.21 /
  屈折 0.13 / 泡 0.08 / IBL 0.04 / 大気+霧 0.04 / 太陽の影 0.02 / スカート ≈0(early-Z が効いている)/ 残り(VS・ヘッダ・基本項)0.30。
  **このシーンは海 + 空 + 太陽だけ** = SSR は即座に空へ抜け、屈折の背景も空、影の caster も無い(実シーンでは SSR/屈折/影が増える)。
  計測用 cvar: `r.Ocean.ProfileDisable`(1 屈折 / 2 太陽の影 / 4 IBL / 8 ローカルライト / 16 大気霧 / 32 空SH / 64 太陽鏡面 /
  128 スペキュラAA / 256 泡レース / 512 泡 / 1024 カスケード0のみ / 2048 傾き分散表。表面評価側は header.debugView の上位 16bit)、
  `r.Ocean.Skirt`。フルパイプラインのハーネスは最終色の読み手(SideEffect パス)が無いと Water/後処理が cull され計測から消える。
  **次の候補(未着手)**: (a) 画素側でも最終 mip に達したカスケードの SampleGrad を省く(頂点生成と同じ分岐。遠景の画素で 0.2ms 級)、
  (b) derivs と displacement を 1 枚へ詰めて SampleGrad を半減、(c) SSR の半解像度化(実シーンでの負荷を測ってから)、
  (d) 屈折の深度 2 回読みの統合、(e) ヘッダの画素ごと全読み(544B)を必要フィールドだけに。
- **済(2026-09-16 遠景 LOD の密度 / 幾何スペキュラ AA / 太陽の角半径)**: (1) **遠景 LOD**: §1 メッシュ(全 LOD 64 quad・
  10 段・画面密度 `r.Ocean.MeshPixelsPerQuad`)。遠景の世代 `kFarUpdateLod` は 6、velocity は LOD ≤ 4(いずれも旧と同距離)。
  (2) **幾何スペキュラ AA**(`SpecularAa.slang` の Tokuyoshi & Kaplanyan 2019。不透明経路と同じ強度 `gSpecularAaStrength`):
  forward の水面で ddx/ddy(N) のカーネル α² を、未解像傾き分散(残差表)と**足し合わせる**。残差表 = 読んだ mip より細かい波で
  失われた分散、カーネル = mip で解像した法線場が 1 画素内で振れる量(テクセル間補間・カスケードの重なり・浅い角度)で帯域が違う。
  等方 roughness(IBL/SSR/ローカルライト)と太陽の軸別 α の両方へ入れる(軸別は 2σ² を足す関数なので半分を渡す)。
  VisBuffer の不透明フォールバック(OceanResolve)は未対応(解析微分が要る)。
  (3) **太陽の角半径**(エンジン全体): `GpuDirectionalLight.angularRadius`(+28。`DirectionalLightComponent` の度単位プロパティ、
  既定 = 実太陽 0.2665°)。遅延ライティングと水面は `DirectionalLightSpecularDir`(角半径 θ の円錐 = 距離 1・半径 sin θ の
  球面光源として既存 `SphereLightSpecularDir` を流用)で鏡面だけ代表方向 + エネルギー正規化、水面の異方性 GGX は軸ごとの α/α' の積。
  凪の水面は α ≈ 0.0025 と太陽の広がり sinθ/2 ≈ 0.0023 が同程度 = 点方向のままでは光点が細く硬すぎた。パストレーサの太陽円錐も
  ライトの値を使う(0 = 実太陽へフォールバック)。
  **将来の検討(保留)**: 空の反射の異方性フィルタ(Bruneton 2010 型の傾き分布による楕円フィルタ)。環境反射/SSR は等方 roughness の
  まま(太陽だけ異方性)。やるなら (a) 残差表を引く足跡の異方性化(浅い角度で視線方向に伸びる分。現状は `OceanCascadeMip` が長軸で
  等方に選ぶ)と異方性サンプラをセットで、(b) 環境反射に曲げた反射ベクトル近似。AAA タイトルでの完全な楕円フィルタの採用は未確認。
- **済(2026-09-15 波高と LOD 境界の監査)**: (1) **波高の正規化**(§1。Hs が設計の √2 倍だった → 物理値。破壊的変更・
  演出は Dramatic プリセット)。(2) **共有境界のビット一致**(§1 メッシュ。LOD 別量子化の丸め差 + 斜め角)。(3) **遠景の世代**:
  旧「遠景 LOD ≥ 4 をノードごとに位相をずらして 2/4 フレームに 1 回」は隣接ノードの共有辺を別時刻の波にしていた。→ 全遠景ノードを
  同じフレーム(`_farEpochFrame`)に生成し、遠景と頂点を共有する細かいノード(lod + δ ≥ kFarUpdateLod)は世代外フレームで
  その頂点を**書かない**(CS `freezeLod`。ping-pong で書く側が最後に書いた側と違えば `frozenSourceSrv` から写す)。現世代の値を
  持たない遠景(接触)ノード(新規 / 世代フレームに錐台外)を描くフレームは世代を前倒しする。スカートも世代に揃える。
  コスト = 遠景生成が「毎フレーム分散」から「世代フレームに集中」へ(総量は同じ。Medium で 2 フレームに 1 回の山)。
- **済(2026-09-06 AAA 設定監査)**: 明らかな桁違い = (1) FFT N=512 全カスケード同一(AAA は 256 標準)、(2) 全 LOD 256² 頂点 × 128 ノードを毎フレーム CS 生成
  (1,040 万頂点/163MiB。AAA は 50〜100 万頂点を頂点段で変位)、(3) 水面 SSR がフル解像度 Hi-Z 48 反復。対応: **カスケード別 N**
  (`CascadeResolution`: うねり c=3 は N/4・下限 128。IFFT/Finalize/mip/H0/傾き表が同格子)・**`r.Ocean.Quality` 既定を Medium(N ≤ 256・
  遠景 2 フレームに 1 回)**に変更 = PL_Sponza の 1152(→512)設定でも 256 で回る。実測(Medium・錐台 47 ノード): **≈1.0ms GPU**
  (VertexGen 0.4〜0.5・IFFT 0.26・他 0.3)。**未着手(設計変更)**: 遠景 LOD の頂点密度(64²)= 辺吸着が 2:1 前提で 4:1 の
  一般化が要る / 水面 SSR 半解像度 = 水の法線・深度プリパスが要る / 頂点シェーダ変位(頂点バッファ生成の廃止)= meshlet 経路の頂点プル設計変更。
- **済(2026-09-06 GPU 予算)**: 指摘「通常経路が最大負荷固定(126 ノード全再生成 = 1,070 万頂点/163MiB、4 カスケード×5 IFFT、
  2048² 泡 sim + 全 mip、カリング/品質段階/回帰試験なし)」への対応。(a) **頂点生成の視錐台カリング**: WaterNode が全 view の錐台を
  `OceanFeature::AddViewFrustum` で登録(正射影ペイン含む)し、今+前フレームの union に入らないノードは生成しない(初回は必ず生成。
  cut は変えない = 描画側の meshlet カリングはそのまま)。(b) **遠景の間引き**: LOD ≥ 4 は品質 Medium で 2 フレーム、Low で 4 フレームに
  1 回(位相はノードでずらす)。スカートも同間隔。(c) **泡クリップマップ 2048²→1024²**(テクセル 2m。細部は PS のレースノイズが担う。
  sim+mip が 1/4)。(d) **`r.Ocean.Quality`** 0/1/2 = N 上限 128/256/コンポーネント値 + 間引き間隔。(e) **回帰試験**
  `OceanFeatureTest.VertexGenerationIsCulledByViewFrustumAndFarLodInterval`(`GeneratedNodeCount()` = 生成ノード数のコストモデル:
  錐台で 4 分の 1 以上落ちる・Low で 4 フレーム合計 < 4×active)。GPU 実時間の計測は RHI 抽象にタイムスタンプ API が無く
  (D3D12 専用 `DeviceD3D12::AllocateTimestamp`)、ノード数のコストモデルで代替している = **GPU 時間の回帰試験は未**。
  IFFT は 4 カスケード×5 本のまま(256² は 1 本 0.05ms 級で支配的でない)。
- **済(2026-09-06 泡の見え方)**: 波頭判定は風波のみ(`WindWaveHeightBound`。うねりは砕けない)・gain 1.2/decay 0.6/sharpen 4・
  PS 整形 = 密な芯 + 風向 3 倍引き伸ばしの尾根ノイズしきい値溶解レース(`OceanShading.slang`)。実機(PL_Sponza 沖カメラ)で
  塊が波頭沿いの筋/斑に変わることを確認。残 = 泡の内部テクスチャ・砕波前面・長い風下筋。
- **済(2026-09-05 沖 第 2 弾)**: うねりカスケード(L3)+ うねり成分 / **異方性傾き分散**(`OceanSlopeResidualTable` = along/across の 2 表 →
  ヘッダ 544B・太陽鏡面は `SpecularDAniso`/`SpecularVAniso` で接線 = 風向 → 太陽の道が風向に細長い)/ **大気パースペクティブ**(スカイパスと同じ
  3D LUT を水面 PS が自分で掛ける。**LUT の alpha は不透明度(1−透過率)= `color·(1−a)+rgb`**。`r.Ocean.AerialPerspective`)/ **水面 SSR の Hi-Z**(WaterNode が不透明深度の Max Hi-Z を transient で積み、
  `WaterTraceHiZ` が画面全域を走査。`r.Ocean.HiZ` 0 で旧 24 歩線形へ)。transient 資源の index は b2 `LightingPassConstants.water*` 欄で渡す
  (海ヘッダは PrepareView upload なので載せられない)。実機目視は未。
- **済(2026-09-05 沖の見え方)**: 方向分布を周波数依存 + うねり(§1)/ 泡ディテール = ワールド固定 2 オクターブ value noise
  (`OceanShading.slang` `OceanValueNoise`。0.7m/2.9m、足跡 0.5m 超でフェード)で縁を千切る + **水面直下の気泡層** `submerged`
  (泡の周囲・泡跡で水を白く濁らせる。ShadeWater で拡散層を 35% まで混ぜる)/ **波頭の高さで散乱を変調**(`crest` =
  0.5 + Σh·foamInvHeightBound·1.5。空散乱 ×(0.7+0.6c)・太陽散乱 ×(0.5+c)・SSS ×(0.4+1.2c) = 波頭が透けて谷が暗い)。実機目視は未。
- **M2 残**: 水中(カメラ没水時のフォグ/裏面。裏面は法線反転の暫定のみ)・RT 反射連携(平面反射 + 当たり先シェーディングの
  共有経路が要る)・泡テクスチャ資産(手続きノイズはあるが、Foam Mask ピンにテクスチャを繋げばグラフ側で模様を足せる)・
  ピッキング(水パスより前に走る)。
- シャドウ/probe は共有 cut(**フレームに 1 回契約** = `FrameGate`: context ごとの FrameCount が混ざっても先頭 view が
  駆動し、駆動 view が閉じても次フレームで復帰。旧「最大カウンタ」方式は駆動 view が消えると凍結した。Terrain も同じ)。
- M1 残: 浅瀬減衰・打ち寄せ波(Terrain 高さ / 深度マスク連携。海岸のあるテストレベルが前提)。
- M3: ゲームプレイ水面高さ API(CPU で 64² FFT を同スペクトルで評価 = Sea of Thieves 型)→ Jolt 浮力。
- M4: 近景の局所シミュレーション(浅水 / Wave Particles)合成。

## 6. 検証
- `Zen-RendererTests.exe --gtest_filter=Ocean*`:
  `OceanSpectrum.*`(DC=0 / 有限 / 方向分布 / 振幅上限 / hash / 傾き分散表の単調性)、`OceanCut.*`(root のみ / 予算内・LOD 差 ≤1 / 世界絶対キー / edgeLodDelta)、
  `OceanFftGpuTest.*`(**実 GPU**: impulse / CPU 逆 DFT との一致 128・256・512 / Hermitian パッキング / 単一波の Finalize 解析値)、
  `OceanFeatureTest.*`(1 世界 1 個 / cut 予算 / 毎フレーム実行が検証エラーなし / 解像度切替)。
- エディタ(実機): `r.VisBuffer 1` → Entity + Add Component `OceanComponent` → 海面が表示され時間で動く。`r.Ocean.DebugView 1/2`、wireframe で
  LOD 遷移に亀裂なし、選択アウトライン・picking・CSM 影。`r.Ocean.Resolution 128/512`、風パラメータ変更で波形が変わる。PIX でパス順序と
  `OceanVertexGen` の GPU 時間(64 ノード時)。**実機目視は未**(2026-08-30)。

### 6.y レビュー(2026-09-08)の判定と修正

| 指摘 | 判定 | 対応 |
|---|---|---|
| 水面ノードを通常の `DrawIndexed` で描いており、ノード内の meshlet カリングが効かない(1 ノード = 131,072 三角形) | 妥当。水はマテリアルの `water` 分岐で Water リストへ forward PSO として積むため、G-Buffer/meshlet/シャドウ経路には出ない | 部分対応。格子分割を `BuildGridTopology(patchesPerSide)` で外から差せるようにし、**水平線スカートを 1/64 の三角形数へ**(平板なので見た目不変)。ノード本体の分割数低減は**見た目が変わる**(lod0 の頂点間隔 = 最細カスケードのテクセル)ため、Water パスの実測と目視を経て判断 |
| 品質を下げても水面ピクセルの反射が軽くならない(Hi-Z 48 歩がハードコード) | 妥当。`r.Ocean.Quality` は FFT 解像度と遠景の頂点更新間引きしか動かしていなかった | `LightingPassConstants.waterSsrHiZSteps` / `waterSsrLinearSteps` を追加し、品質段階でトレース歩数を配る(High 48/24・Medium 32/16・Low 16/10)。`r.Ocean.Reflection 0` で歩数 0 = トレースせず IBL のみ(反射のコスト比較用) |
| 屈折オフセットがワールド法線 XZ をそのまま画面 UV に加算しており、カメラの向きに追従しない | 妥当 | 法線のズレを**ワールドで与えて再投影**し、その画面差分をオフセットに使う(距離減衰は投影の 1/w が担う) |
| 吸収の厚みがビュー前方軸の深度差で、視線に沿った距離ではない | 妥当だが影響は小さい(画面中心からの角度の割線だけ。画角 60° の隅で約 15%) | 同じ視線上の 2 点なので、水面の視線距離 ÷ ビュー深度を厚みに掛ける |
| 泡の生成側の調整(指数 4・crestBias 0.1)が表示側の瞬時泡(指数 3・0.4・高さ勾配なし)に反映されておらず、`max(蓄積, 瞬時)` で瞬時値が表示の下限になる | 妥当。2026-09-06 調整の反映漏れ | 発生式を `ZnShaders/Shading/OceanFoamModel.slang` の `OceanFoamSource` に一本化し、蓄積 CS と表示 PS が同じ式・同じ定数(`OceanSimulation::kFoamSharpen` / `kFoamCrestBias`。ヘッダ経由で PS へ)を通る |
| 遠景の更新間引きが隣接ノードを別フレームで更新するので共有辺の一致が崩れる | 妥当。加えて LOD 別の量子化ステップ差で同じ高さが別格子に丸まる・斜めの角は吸着対象外、も一致を崩していた(2026-09-15 監査) | 対応済(2026-09-15): 遠景の世代 + 遠景接触頂点の凍結 / 量子化格子のワールド整合 + 共有境界の δ 規則 / 角の LOD 差。VB 読み戻しのビット一致試験で検証 |

### 6.x レビュー(2026-09-06)の判定と修正

| 指摘 | 判定 | 対応 |
|---|---|---|
| 正射影ビューが先に描かれると透視ビューの LOD が更新されない(OceanFeature.cpp `UpdateLod`) | 過大。hint は sticky なので cut は**前フレームのメインカメラ**で作られる = 1 フレーム遅れ(LOD 環は数百 m 単位、カメラ 10m/s で 0.17m)。恒久的に更新できないわけではない | 未対応(影響が測定不能なほど小さい。cut と頂点生成の対を同一グラフに保つ現設計を優先) |
| 複数ビューの錐台 union が 3 ビュー以上で崩れる(`AddViewFrustum`) | 妥当。`frameIndex != _frustumFrame` は context ごとに FrameCount が違うと毎回 swap+clear になり、先頭ビューの錐台が落ちる(そのペインの波が更新されない)。現状は EngineLoop が全 context に同じ FrameCount を配るので顕在化しないが、プレビュー/サムネイル等の独自カウンタで再発する | `FrameGate` で新フレームを検出(`_frustumGate`) |
| 解像度・スペクトル変更後、遠景頂点が最大 4 フレーム古いまま | 妥当(Low 品質で 4 フレーム、錐台外ノードは無期限)。エディタ操作時だけの一瞬のポップ | `OceanSimulation::SetSettings` が変更有無を返し、変更フレームは錐台/遠景間引き/スカート間引きを無視して全ノード再生成(`_regenerateAllNodes`) |
| 0.5 秒超のヒッチで泡が全消去 | 妥当(1 フレームではなく数秒かけて再蓄積するまで泡が無い。窓ドラッグ/シェーダコンパイル/ロードで毎回起こる) | 前進ヒッチは位相だけ絶対時間へ再同期し、泡は dt=0.5s で進めて保持。巻き戻し/非有限は従来どおり両方リセット |
| 長時間セッションで float 時刻精度が不足 | 妥当。1h で ulp 0.24ms、8h で 2ms: dt が量子化され泡の移流が刻む。位相自体は per-texel の dt 積算なので絶対時刻の精度には依存しない | `ViewportContext`/`RenderView` の時刻を double 化(`TimeSecondsPrecise`、float 版は互換維持)。海洋の dt は double 差分、絶対時刻は reset 時のみ 16384s で折り返して float 化 |

