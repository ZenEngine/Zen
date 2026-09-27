# 乱数ストリーム(RandomStream / PCG32)

2026-09-27 起草・同日 段階 1〜4 実装済(§8)。ゲームプレイ・ツール・エンジン内部で使う「シード付き乱数」の形を決める。
C# 側は `ZnRandom`(`ZenManaged/ZnRandom.cs`・PCG32)が 2026-09-27 に実装済で、GameVerificationLoop.md §6.2 がその契約。
本書はそれを**言語をまたぐ 1 つの定義**に昇格させ、C++ 側の `zen::RandomStream` を同じビット列で足す。

## 0. 結論

| 論点 | 決定 |
|---|---|
| グローバルな乱数 API | **作らない**(ゲームプレイ用には)。`Rand()` のような呼び出し元を選ばない入口は決定性を壊す唯一の原因になる |
| スレッドローカル | **決定性の道具にはならない**ので採らない。どのワーカーがどのタスクを拾うかは実行ごとに違い、列の消費順が変わる。使うのは「再現しなくてよい乱数」(Guid・一時名・ジッタ)専用の `Random::Entropy*` だけ |
| 形 | **値型のストリーム `RandomStream`**(32 byte = state/increment/seed/draws)。所有者が持ち、引数で渡す。根は seed から作り、名前で派生する |
| アルゴリズム | **PCG32**(現行の C# と同じ)。xoshiro との比較は §6。派生時に seed も混ぜる改善を入れる(§5-2) |
| C++ ⇔ C# | 同じ seed・同じ名前 → **同じ列**(golden を両言語で固定。CurveAsset.md と同じ作法) |
| 状態なしハッシュ | 手続き配置・植生・侵食は今のまま「(seed, 位置, salt) のハッシュ」。ストリームにしない(§3-3) |

## 1. 現状

| 場所 | 何を使っているか | 性質 |
|---|---|---|
| `ZenManaged/ZnRandom.cs` | PCG32。根 `Gameplay` / `Visual`・`Derive(name)`・`Snapshot()`・`DrawCount` | ゲームプレイの真実。状態はスナップショットのハッシュに入る |
| `Core/Private/Misc/Guid.cpp` | `thread_local std::mt19937_64`(`random_device` 種) | 再現不要。OS エントロピー |
| `PlacementCook/PlacementHash.h` | splitmix64 系のミキサ。`(id, salt)` → u32 / Fixed | 状態なし。cook の決定性の源 |
| `RenderCore/FoliageScatterGen.h` | `FoliageHashCell(seed, cx, cz, salt)`(シェーダと同一) | 状態なし。GPU と一致 |
| `TerrainCook/Erosion.h` | 整数ハッシュ(seed, index, salt)。`std::mt19937` は使わない(移植性) | 状態なし |
| C++ ゲームプレイ / エンジン | **共通の生成器が無い**。`std::rand` / `<random>` を各所で使うと再現できない | 本書で埋める |

つまり「ゲームプレイ = C# の名前付きストリーム」「オフライン生成 = 状態なしハッシュ」という 2 本立ては既に出来ている。
足りないのは C++ 側の同じ生成器と、両者を跨ぐ規約(所有・派生・スレッド・保存)の明文化。

## 2. 他所の設計と学び

他フレームワークは根拠ではなく参考(公開 API の形だけを見る)。

### 2-1. Unity `UnityEngine.Random`(静的グローバル)

- xorshift128 の**プロセス全体で 1 つの状態**。`InitState(seed)` と `state` の get/set。
- 問題: パッケージ・エディタ拡張・VFX・自分のコードのどれが 1 回引いても以後の列が全部ずれる。
  「`Random.state` を退避して呼んで戻す」という回避が定番化しているのが設計の敗北を示している。
- メインスレッド以外から呼ぶと例外。Job/Burst からは使えない。
- **学び**: 呼び出し元を選ばないグローバル入口を作ると、決定性は「誰も触らない」という運用でしか守れない。Zen ではこれを作らない。

### 2-2. `Unity.Mathematics.Random`(値型・ストリーム)

- 32bit 状態の xorshift32 を持つ `struct`。`InitState(seed)`・`CreateFromIndex(index)`(index をハッシュして種にする)・
  `NextFloat/NextInt/NextFloat3Direction/NextQuaternionRotation` など。
- Job では「ジョブ index → `CreateFromIndex`」で**ワーカーごとではなく仕事ごと**にストリームを作る。これが並列でも再現する唯一の形。
- 弱点: 状態 32bit(周期 2^32−1)・seed 0 禁止・複数ストリームの独立性はハッシュ頼み。
- **学び**: 値型 + 「識別子 → ストリーム」の派生。Zen の `Derive(name)` / `Derive(key)` はこれに当たる。

### 2-3. `System.Random`(.NET)

- インスタンス型。種なしは xoshiro256\*\*、**種ありは旧 Knuth 減算法**でランタイム版によって列が変わり得る。`Random.Shared` はスレッド安全。
- **学び**: 標準ライブラリの生成器は「同じ種で同じ列」をランタイム・言語を跨いで保証しない。C++ ⇔ C# で列を合わせるなら自前の小さな生成器しかない。

### 2-4. Unreal(`FRandomStream` と `FMath::Rand`)

- 決定性が要るところは `FRandomStream`(インスタンス・`Initialize(seed)`・`FRandRange`・`VRandCone` など)、
  どうでもよいところは `FMath::Rand`(グローバル)という**二本立て**。Blueprint にも「Random Stream」版ノードが並ぶ。
- **学び**: 二本立てにすると「どっちを使うべきか」を毎回コードレビューで守る必要がある。Zen は決定性版だけを公開 API にし、
  再現不要な方は名前で明確に別物(`Entropy`)にして、ゲームプレイからは見えにくくする。

### 2-5. Unity 界隈で一般的な拡張

- **ノイズ型 RNG**(Squirrel Eiserloh の GDC 講演で広まった "noise-based RNG"): 状態を持たず `hash(position, seed)` で引く。
  順序に依存しないので、生成物・配置・地形に向く。Zen の PlacementHash / FoliageHashCell / Erosion がまさにこれ。
- **DOTS の per-entity `Random` コンポーネント**: エンティティごとに `Random` を持ち、システムはそれを更新する。
  Zen では「所有者がストリームを持つ」(§3-2)がこれに当たる。
- **学び**: 「状態を進める列」と「位置のハッシュ」は用途が違う道具で、両方要る。混ぜずに名前で分ける。

## 3. 決定

### 3-1. グローバル / スレッドローカルを採らない理由

- GameVerificationLoop.md §2 の保証は「同一ビルド・同一 seed・同一入力 → 同一ハッシュ列」。ハッシュには乱数の位置が入る(§5.2)。
  グローバル生成器があると、UI・デバッグ描画・診断が 1 回引くだけで判定の列がずれる。ずれた原因は探せない。
- スレッドローカルはデータ競合を消すだけで、**どのスレッドが何回引いたか**は TaskSystem の割り当て次第で毎回変わる。
  並列で再現させる形は「仕事の識別子から派生したストリームを仕事ごとに持つ」(§3-2 / 2-2)であって、スレッドごとの状態ではない。
- C# 側のゲームプレイは ZnTask 統合で単一スレッド(スレッドプール禁止)なので、`ZnRandom.Gameplay` のような静的な根は
  「グローバル」ではなく「Play が所有する唯一の根」。Play 開始で作り直され、スナップショットに入り、名前で派生する。
  これは残す。C++ に同じものは**置かない**(§5-3)。

### 3-2. 所有と受け渡し

- `RandomStream` は値型。**所有者が 1 つ**(コンポーネント・システム・ジョブ・テスト)。共有したいときは参照で渡す。コピーは別の列になる
  (コピーした時点から同じ列を 2 本進める)ので、コピーは意図があるときだけ(巻き戻し・分岐評価)。
- 根: seed から `RandomStream::FromSeed(seed, stream)`。派生: `Derive(name)` / `Derive(key)`(§5-2)。
  **呼び出し順で分けない・名前(または安定な識別子)で分ける**。機能を足しても他の列が変わらない。
- 並列: 仕事 `i` は `root.Derive(i)` を持つ。ワーカー数・実行順に依らない。
- Entity/コンポーネント単位: 派生キーは**永続 id**(EntityId・コンポーネント key。EntityReference.md)であって、ランタイム handle・配列 index・
  生成順ではない(生成順は DeferredDestroy の同期点で変わり得る)。

### 3-3. 状態なしハッシュとの住み分け

| 欲しいもの | 使う道具 |
|---|---|
| 「次の 1 個」が要る・履歴に依存してよい(弾のばらつき・ドロップ抽選・AI の迷い) | `RandomStream` |
| 「その位置・その個体の値」が要る・順序に依存してはいけない(配置・地形・植生・GPU) | 状態なしハッシュ(`Hash::Mix64` 系) |
| 再現しなくてよい(Guid・一時ファイル名・ネットワークのジッタ) | `Random::Entropy32/64()`(thread_local・OS 種) |

状態なしハッシュは今 3 か所が自前で持っている(§1)。**本書の範囲では触らない**が、ZnCore に 1 本(`ZnCore/Math/Hash.h`: splitmix64 finalizer・
`HashCombine64`・`Hash01`)を置いて寄せる作業を後続にする(golden はそれぞれ既にあるので置き換えは検証できる)。

## 4. 形

### 4-1. C++ `zen::RandomStream`(ZnCore/Math/RandomStream.h・新)

```cpp
struct RandomStream final  // 32 byte・trivially copyable・全 constexpr(導出ベクトル系を除く)
{
    RandomStream() noexcept;                                // = (seed 0, stream 0) の固定列
    RandomStream(uint64_t seed, uint64_t stream = 0) noexcept;                     // PCG32 の標準 seeding(C# と同一)
    static RandomStream FromSeed(uint64_t seed, uint64_t stream = 0) noexcept;
    static RandomStream FromEntropy() noexcept;                                    // OS 種。再現不要な用途だけ

    RandomStream Derive(StringView name) const noexcept;   // 名前 → (seed', stream')。§5-2
    RandomStream Derive(uint64_t key) const noexcept;      // 安定 id / 仕事 index 用

    uint32_t NextU32() noexcept;                            // [0, 2^32)
    uint32_t NextU32(uint32_t bound) noexcept;              // [0, bound)。bound==0 → 0(引かない)
    uint64_t NextU64() noexcept;                            // 2 回引く(上位が先)
    int32_t  NextInt(int32_t maxExclusive) noexcept;        // 偏りなし。max<=0 → 0(引かない)
    int32_t  NextInt(int32_t minInclusive, int32_t maxExclusive) noexcept;
    float    NextFloat() noexcept;                          // [0,1) 24bit = (NextU32() >> 8) * 2^-24
    float    NextFloat(float min, float max) noexcept;
    double   NextDouble() noexcept;                         // [0,1) 53bit(C# と同じ組み立て)
    bool     NextBool(float probability = 0.5f) noexcept;
    Vector2f NextInsideUnitCircle() noexcept;               // 棄却法(C# と同じ)
    Vector3f NextInsideUnitSphere() noexcept;
    Vector3f NextUnitVector() noexcept;                     // z 一様 + 方位角(C# と同じ)
    Vector3f NextCone(const Vector3f& axis, float halfAngleRad) noexcept;
    Quaternion NextRotation() noexcept;
    template <class T> void Shuffle(TSpan<T> items) noexcept;   // Fisher–Yates(末尾から・NextInt(i+1))

    void Advance(uint64_t delta) noexcept;                  // O(log n) の先送り(LCG の性質)。リプレイ・スキップ用
    uint64_t Seed() const noexcept;  uint64_t Increment() const noexcept;  // 列の識別(派生の入力)
    uint64_t DrawCount() const noexcept;                    // 診断・スナップショット用(状態とは別に数える。Advance 分を含む)

    struct State { uint64_t state, increment, seed, draws; };
    State GetState() const noexcept;  void SetState(const State&) noexcept;  // 保存/復元・ハッシュ対象
};

namespace Random { uint32_t Entropy32() noexcept; uint64_t Entropy64() noexcept; }  // thread_local・非決定
```

- `NextInt` の偏り除去は **Lemire の乗算+閾値法**(`(uint64)r * bound >> 32`、下位が閾値未満なら引き直し)。
  旧 C# は OpenBSD 型の剰余棄却で結果が違ったので、C# も同時に揃えた(2026-09-27)。
- `Hash.h`(新・`ZnCore/Math/Hash.h`): `Hash::Mix64`(splitmix64 finalizer)・`Hash::Combine64`・`Hash::Fnv1a64`。派生と状態なしハッシュの正典。
- 導出系(ベクトル・回転・Shuffle)は**引く回数と順序を仕様に書く**(上の注記)。ここが言語間で違うと列が合わなくなる。
- 演算はすべて整数か、float の丸めが一意な式(乗算 1 回・加算 1 回)に限る。`sin/cos` を使う `NextUnitVector` は
  「ビット一致は同一プラットフォーム内」とし、言語間 golden は `NextU32/NextInt/NextFloat/NextDouble/Derive/Advance` に限る。

### 4-2. C# `ZnRandom`(既存・変更点)

- 名前は `ZnRandom` のまま(GameVerificationLoop.md §6.2・スナップショットの参照元)。中身は §4-1 と同一(2026-09-27 に揃えた):
  `Derive` の seed 混合(§5-2)・`NextInt` の Lemire 化・`Advance`・`Next64`・`Next32(bound)`・`NextInsideUnitSphere`・`NextCone`・`NextRotation`・
  `Shuffle`・`Derive(ulong)`・`Increment`。`Name` は診断専用で列の識別には使わない。
- `Snapshot()` の形(state, increment, draws)は変えない。

### 4-3. Slang

対象外。GPU は状態なしハッシュ(Core.Sampling の既存)を使う。EffectSystem の粒子乱数も状態なし。

## 5. 規約

### 5-1. seeding(PCG32 標準・C# 既存と同一)

```
increment = (stream << 1) | 1
state = 0; step(); state += seed; step()
```

### 5-2. 派生(現行からの変更)

旧 C# の `Derive(name)` は **seed を据え置いて increment だけ変えていた**。PCG の複数ストリームは加算定数が違うだけなので、
同じ seed の 2 ストリームは相関を持ち得る(§6 の批判点)。派生では両方を変える。入力は親の**列の識別 = (seed, increment)** と
子のキーだけ(親の名前や位置は入らないので、名前を持たない C++ でも同じ列になる):

```
key     = Fnv1a64(name)                       // Derive(name)
key     = Mix64(id ^ 0xA0761D6478BD642F)      // Derive(uint64 id)
h       = Mix64(parentSeed ^ 0x9E3779B97F4A7C15)
h       = Mix64(h ^ parentIncrement)
h       = Mix64(h ^ key)
seed'   = h
stream' = Mix64(h ^ 0xD1B54A32D192ED03)       // increment' = stream'*2+1
```

両言語で同じ関数。C# の `Name`(`親/名前`・`親/#id`)は診断専用。`ZnRandom.Visual` の根は `(Mix64(seed ^ 0x9E37…), stream 1)`。

### 5-3. 根の所有(C++ と C# で同じストリームを 2 人が進めない)

- ゲームプレイの根は **C# の `ZnRandom.Gameplay` だけ**。seed の真実は `WorldGameSettings.seed`(C++)で、Play 開始に C# へ渡る(既存)。
- C++ のゲームプレイ側コード(あるとしても)が同じ名前の派生を独立に持つと、位置が別々に進んで判定が食い違う。
  **同じ名前のストリームを両言語で持たない**。C++ 側に判定用の乱数が要る場合は、その所有者(コンポーネント/システム)が
  `seed` から `Derive("cpp/...")` した自分のストリームを持ち、スナップショットへ `GetState()` を登録する(登録口は未作成。§9)。
- エディタ(非 Play)では seed 0 の固定列(現行どおり)。

### 5-4. スレッド

- `RandomStream` はスレッド安全でない(値型・所有者が 1 つ)。並列は `Derive(index)` で分ける。
- `Random::Entropy*` だけ thread_local。ゲームプレイ・cook から呼ぶのは禁止(C# は `System.Random` 禁止の既存ルールと同じ枠。C++ は CI の grep)。

### 5-5. 保存

- セーブ/リプレイに入れるのは `State{state, increment, draws}`(24 byte)。seed と名前から作り直せるので、**名前と draws** だけ保存して
  `Advance(draws)` で復元する選択肢もある(小さい・改変に強い)。既定は State 直保存、`Advance` 復元はスナップショットの差分表示用。

## 6. PCG32 か xoshiro か

| 観点 | PCG32(状態 64bit・出力 32bit) | xoshiro128\*\* / 256\*\*(状態 128/256bit・出力 32/64bit) |
|---|---|---|
| 速さ | 64bit 乗算 1 回 + xorshift/rotate。x64/ARM64 で 1〜2ns | 加算/回転/シフト数回。同程度。C# でも同程度 |
| サイズ | 16 byte(state+increment)。increment 固定なら 8 byte | 16 / 32 byte |
| 周期 | 2^64 | 2^128−1 / 2^256−1 |
| 複数ストリーム | **increment で 2^63 本**(名前 → ストリームが自然)。ただし加算定数違いは相関し得る → §5-2 で seed も混ぜる | `jump()` で 2^64 / 2^128 刻みの部分列。任意の「名前 → 列」は seed のハッシュで作るしかない(結局同じ) |
| 任意の先送り `Advance(n)` | **O(log n)**(LCG) | 固定幅 jump のみ。任意 n は O(n) |
| 種の制約 | なし(0 も可) | **全ゼロ禁止**。splitmix64 で種を作る手順が要る |
| 統計品質 | BigCrush 通過。線形性なし(出力関数が非線形) | \*\* 変種は通過。`+` 変種は下位ビットが線形(float 用途なら上位を使うので実害小) |
| 64bit 出力 | 2 回引く(PCG64 は 128bit 乗算が要り C# で遅い) | 256\*\* はネイティブ |
| 言語間の一致 | `ulong` 乗算だけ。C# / C++ / 将来の Slang でも書ける | 同様に容易 |

**PCG32 を採る**。理由は (a) 既に C# の真実で GameVerificationLoop の契約・スナップショット形式に組み込まれている、
(b) 「名前で列を分ける」「n 回分飛ばす」という本書の 2 つの要求に構造的に合う(xoshiro は両方ハッシュ/線形走査で代替する側)、
(c) ゲームが要るのは 32bit 出力(float 24bit)で、64bit 出力の優位が効かない。
xoshiro が勝つのは「大量の 64bit 乱数」か「状態 256bit の長周期」が要る場面で、どちらも今の用途に無い。
ストリーム相関の批判は §5-2(派生で seed も混ぜる)で潰す。アルゴリズムは `RandomStream` の内側なので、将来替えるなら golden の更新だけで済む。

## 7. 決定性の範囲

- 保証: 同一の (seed, 名前, 引いた回数) → `NextU32/NextU64/NextInt/NextFloat/NextDouble` はプラットフォーム・言語を跨いでビット一致。
- 保証しない: `sin/cos/sqrt` を含む導出値(`NextUnitVector` など)の**言語間**ビット一致。同一ビルド内では一致(GameVerificationLoop.md §5.3 の範囲と同じ)。

## 8. 実装計画

| 段階 | 内容 | 完了条件 |
|---|---|---|
| 1 ✅ | `ZnCore/Math/RandomStream.h` + `Core/Private/Math/RandomStream.cpp`・`ZnCore/Math/Hash.h`・`Random::Entropy*`(Guid.cpp の thread_local を移した) | CoreTests `RandomStreamTest`(10 本): 参照ベクトル(PCG32 公式の seed=42, stream=54 の先頭 6 個)・`Advance(n)` == n 回 `NextU32`・`NextInt` の一様性(χ²)・`Derive` の同名同列/異名異列・State 往復・Shuffle |
| 2 ✅ | 両言語 golden = **同じ定数を両方のテストに書く**(CurveAsset.md と同じ作法。JSON 共有はしない)。C# `ZnRandom` を §4-2 に揃えた | CoreTests `RandomStreamTest.Golden*` と ScriptingTests `ScriptRandomTest`(C# 側 `SelfTest/RandomProbeScript.cs` が全チェックを走らせ transform.X/Y に通過数/総数を書く)が同じ値。ScriptVerificationLoopTest は実行間の一致だけ見るので更新不要だった |
| 3 ✅ | 棚卸し(2026-09-27): テスト・Thirdparty を除くと `<random>` は Guid.cpp だけだった → `Random::Entropy64` へ。ほかは全部 状態なしハッシュ | `<random>` を include するのは `Core/Private/Math/RandomStream.cpp` だけ |
| 4 ✅(C#) | 生成器 `ZenManaged.SourceGen` に **ZENSG008**(`System.Random` の new / `Random.Shared` / メンバ参照。アセンブリ名が `Tests` で終わるものは除外)。C++ 側の grep CI は未 | ZenManaged のビルドで仮ファイルに 3 件出るのを確認して削除 |
| 後続 | `ZnCore/Math/Hash.h` へ状態なしハッシュを集約(§3-3) | 3 か所の既存 golden が変わらない |

## 9. 未決

- C++ 側でゲームプレイ判定に乱数を使う所有者が現れたときの**スナップショット登録口**(§5-3)。現時点で該当者が無いので作らない。
- `RandomStream` を reflection の field 型として許すか(コンポーネントが「自分の列」を保存する形)。当面は `seed` を field にして
  ランタイムで `Derive(コンポーネント key)` する方針。要望が出たら再検討。
