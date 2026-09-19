# Asset/Resource ランタイム API とワークフロー(v2・クリーン設計)

本体設計 `AssetSystemV2.md` §7(Runtime Plane)の詳細化。

**方針: 現行 API との互換は持たない。既存アセットの破壊も許容する。**
v1 から持ち越すのは「実装」ではなく「正しいと検証済みの意味論」だけ:
Guid 正本ピン / 侵入参照カウント / 世代 detach / dead row / zombie 耐性 /
完了適用はゲームスレッドのみ / ローダ専用スレッド(TaskSystem 不使用)。
これらは v2 でも同じ形で実装するが、API の形・名前・経路は白紙から引き直す。

---

## 1. 識別子とハンドル(役割の分離)

```cpp
/** アセット identity の強型(生 Guid の流通を禁止 — 他の Guid 用途と混線させない)。 */
struct AssetId final
{
    Guid value{};
    [[nodiscard]] bool IsValid() const noexcept;
    // 比較・ハッシュのみ。path や名前は持たない(それは索引の関心)
};

struct ObjectRef final { AssetId asset{}; uint32_t subId{ 0 }; };   // パッケージ内オブジェクト参照
```

| 型 | 意味 | 寿命への作用 | 置き場 |
|---|---|---|---|
| `AssetId` | identity | なし | wire / 索引キー / API 引数 |
| `TResourcePtr<T>` | ロード済みインスタンスへの**ピン** | AddRef/Release | 消費側・Hard 参照フィールドの実体 |
| `TResourceId<T>` | 未ロードでよい参照(AssetId + 解決後のピン) | 解決後は AddRef/Release | Soft 参照フィールド |
| `ResourceLoadRequestPtr` | **ロード操作**の監視/待機 | 生存中は結果をピン | プリロード/レベルロードの呼び出し側 |

原則:
- **「参照」と「操作」を混ぜない**(UE FStreamableHandle 型の分離)。
- **path は API に存在しない** — 唯一の identity は AssetId。path→AssetId の解決は
  エディタ/索引の関心で、ランタイム API の表面から消す。
- `TResourcePtr` はロード状態を持たない — 状態はレジストリ行(§2)が持つ。

**消費側への 3 つの約束**(下の実装を何度作り替えても不変。常駐方針は必ず変わるので、
変わらないものをここに固定する):

1. **Ready = 完全に使える**。半完成のリソースを消費側へ見せない(§3 `TryGet` が
   PayloadReady を返さないのはこの帰結)。
2. **ハンドルを持っている間は使えたまま**。保持している消費側の足元から実体が消えない。
3. **満たしようのないコンテンツはビルド時に落ちる**。実行時に黙って縮退させない
   (hard 依存の循環など → cook で検出して落とす)。

### 参照フィールドは「型が RefKind を決める」(schema 連携)

```cpp
ZNPROPERTY(Field = 3)
TResourcePtr<ResTexture> _albedo;      // → ImportMap kind=Hard(依存合流の対象)

ZNPROPERTY(Field = 4)
TResourceId<ResSound> _footstep;  // → kind=Soft(親の Ready を妨げない)
```

アノテーションで RefKind を別指定しない — 型 = 意味で、読み手に嘘をつかない。
Dependency Visitor(生成)がフィールド型から ImportMap を機械生成する(手動申告は存在しない)。

C++ のフィールドは storage そのものなので、所有を型の外へ隠せない(生ポインタではピンできず、
ImportMap の kind も決まらず、`Reload` の世代 detach も効かない)。C# 側は実体を native スロットへ
押し込めるため、同じ概念がより素直な形で露出する(§3 の C# 節)。

#### hard / soft が決めるのは「自動ロード」だけ — ピンは両方する

この 2 つは独立した性質で、**混ぜない**:

| | 自動ロード(= ImportMap kind) | ピン |
|---|---|---|
| `TResourcePtr<T>` | される。親の Ready 閉包に入る | する |
| `TResourceId<T>` | されない。`LoadAsync` を明示発行する | **解決後はする** |

soft がピンしないと、明示ロードして使い始めた後も誰もそれを生かしていないことになり、上の約束 2 を破る。
今は正本が参照ゼロでもアンロードされないため顔を出さないが、**退避/ストリーミングを入れた瞬間に
ダングリングになる**。

#### ピンしてよいのは、寿命がアセットグラフの外で決まるものだけ

参照カウントの循環を作らせないための規則:

- **コンポーネントのフィールド → ピンする**。寿命はエンティティ/World が決める。アセット側から
  コンポーネントインスタンスを指す辺は存在しないので、輪が閉じない。
- **リソース内部のフィールド → ピンしない**(identity のみ)。ここがアセット → アセットのグラフで、
  **循環しうる唯一の場所**。

判定基準は「破棄されるか」ではなく「**破棄を妨げられうるか**」。

#### 循環は cook で落とす

Ready の定義が「hard 閉包が全部 Ready」という**完成**の述語なので、循環グラフの上では定義不能
(`pendingHardDeps` が 0 にならない)。これは約束 1 を取った代償であって、実行時に辺を切って縮退
させるのは間違い。**cook が hard 依存グラフの循環を検出して落とす**(約束 3)。エラーは循環している
経路を列挙し、**soft にして切れ**と処方まで示すこと。

> prefab が prefab を hard 参照する構成(互いを召喚し合う 2 体の敵)は、デザイナーが普通に作れて
> しまう。壊れた使い方ではないので、検出とメッセージが必須。

(`TStreamingRef<T>` の予約は破棄。residency manager が付いたピン = `TResourceId<T>` そのもの。)

---

## 2. レジストリ行の状態機械(唯一の真実)

状態はリクエストではなく**レジストリ行(AssetId ごと)**が持つ。リクエストは行の合流を待つだけ。

```
                 ┌────────────┐
   Unknown ──→ Queued ──→ Loading ──→ PayloadReady ──→ ReadyWithHardDeps
                 │            │            │(依存 fan-out)      │
                 └────→ FailedSelf ←───────┘        FailedDependency
```

- `PayloadReady` = 自分の decode/正本登録が完了。
- `ReadyWithHardDeps` = 自分 + **Hard 閉包**の全行が PayloadReady。
- `FailedDependency` = 自分は正常だが Hard 閉包に FailedSelf がいる。
- 遷移は全て**ゲームスレッド**(`PumpLoads` 内)。ローダスレッドは decode 結果を渡すだけ。

### 依存合流のアルゴリズム

行に `pendingHardDeps: u32` と `dependentRows: vector<AssetId>`(親側逆辺)を持つ。

1. 行が PayloadReady になった時、product の ImportMap から Hard エントリを列挙し、
   各依存の行を get-or-create(未ロードならローダキューへ)。**リクエスト側の再帰ではなく
   行グラフで共有** — 同じ依存を複数リクエストが二重に数えない。
2. `pendingHardDeps` = まだ ReadyWithHardDeps でない依存数。0 なら即 Ready 昇格。
3. 依存の遷移ごとに親の counter を減算/伝播。昇格・失敗伝播時に待機リクエストへ通知。
4. **循環**: Hard 循環は cook がエラーにする(本体 §4)。ランタイム検出時はデータ破損として
   閉包を FailedDependency へ(ハングさせない)。fan-out 時の DFS in-progress マークで検出。

---

## 3. ResourceManager API(v2 全面)

```cpp
enum class LoadPolicy : uint8_t
{
    WithHardDependencies,  // 既定: Hard 閉包の Ready で完了(「使える」の意味論)
    SelfOnly,              // 自分の decode で完了(prefetch・bulk 再取得の内部用)
};

enum class ResourceState : uint8_t
{ Unknown, Queued, Loading, PayloadReady, ReadyWithHardDeps, FailedSelf, FailedDependency };

class ResourceManager final
{
public:
    //--- 構成(合成ルートのみ)---
    template<ResourceType T> void RegisterType();          // 明示登録(static 自己登録なし・v1 踏襲)
    void RegisterAssetPath(AssetId id, std::u8string absolutePath); // 索引供給(エディタ IPC/カタログ)。
                                                                    // negative cache 解除を兼ねる

    //--- ロード(一次経路は非同期のみ)---
    [[nodiscard]] ResourceLoadRequestPtr Load(
        Span<const AssetId> ids, LoadPolicy policy = LoadPolicy::WithHardDependencies);

    /** ロード済みなら typed ピンを返す。**ロードは起こさない**(状態観測と分離した純参照)。 */
    template<ResourceType T>
    [[nodiscard]] TResourcePtr<T> TryGet(AssetId id) const;

    /** Load+Wait+TryGet の糖衣。**ツール/テスト/エディタ専用**(shipping ではフレーム中呼び出しを警告)。 */
    template<ResourceType T>
    [[nodiscard]] TResourcePtr<T> LoadSync(AssetId id);

    /** procedural/外部生成(fallback 等)を所有登録(合成 AssetId 採番。v1 Add の後継)。 */
    template<ResourceType T>
    [[nodiscard]] TResourcePtr<T> AddProcedural(T&& resource);

    //--- 観測 ---
    [[nodiscard]] ResourceState GetState(AssetId id) const;

    //--- ホットリロード(1 トランザクション)---
    struct ReloadedEntry final { AssetId id{}; uint32_t typeId{ 0 }; };
    /**
    * 指定アセットと、それを import する全ロード済みアセットを detach し、新世代の再ロードを
    * キューへ積む。返り値は detach された一覧(呼び出し側 = binder が型別に再結線する)。
    * v1 の Invalidate + DetachDependents + 再ロード誘発を 1 呼び出しへ統合。
    */
    [[nodiscard]] std::vector<ReloadedEntry> Reload(AssetId id);

    //--- residency ---
    /** CPU bulk を落とす(GPU upload 済み。identity/ヘッダ/ImportMap/ChunkRef は常駐)。bridge が呼ぶ。 */
    void EvictCpuBulk(AssetId id);
    /** 落とした bulk の非同期再取得(policy=SelfOnly 固定)。 */
    [[nodiscard]] ResourceLoadRequestPtr EnsureCpuBulk(Span<const AssetId> ids);

    //--- フレームポンプ(EngineLoop 専用)---
    void PumpLoads();        // Tick 冒頭: 正本登録+状態遷移+リクエスト発火
    void CollectGarbage();   // フレーム末: 参照ゼロ非正本の回収
};
```

v1 から**消えたもの**(復活させない):

| v1 | 廃止理由 |
|---|---|
| `Load(const char8_t* path)` | path は identity ではない。path 起点はエディタ/索引で AssetId 化してから来る |
| `LoadByGuid`(同期 lazy が一次経路) | 一次経路は非同期。同期は `LoadSync`(dev 明示)だけ |
| `Invalidate` + `DetachDependents` の 2 段公開 | `Reload` 1 本(呼び忘れ・順序間違いの余地を消す) |
| 生 `Guid` 引数 | `AssetId` 強型 |
| `RequestLoad` の Self 既定 | 既定は WithHardDependencies(「完了=使える」)。SelfOnly は明示 |

### ResourceLoadRequest

```cpp
class ResourceLoadRequest final
{
public:
    [[nodiscard]] bool IsComplete() const;
    [[nodiscard]] bool HasFailures() const;
    void Wait();                                    // ゲームスレッド専用(ポンプ内蔵)
    void OnCompleted(std::function<void()>);        // 完了済みなら即時呼び

    [[nodiscard]] uint32_t TotalCount() const;      // 直接要求件数(閉包は含めない)
    [[nodiscard]] uint32_t FailedCount() const;
    void ForEachFailure(FunctionRef<void(AssetId, ResourceState)>) const;  // 内訳診断
};
```

- 進捗は**直接要求件数ベース**(閉包件数は依存グラフ次第で膨らみ UI 進捗として無意味)。
- ハンドル破棄 = ピン解放のみ。ロードは完走して正本に残る(プリロード意味論)。
- **キャンセル API は無い**(取り消したい規模の問題は streaming 層の仕事)。

### Resource(型実装者の契約)

```cpp
class Resource
{
public:
    [[nodiscard]] AssetId Id() const noexcept;          // v1 SourceGuid の後継(強型)
    [[nodiscard]] uint32_t TypeId() const noexcept;

    //--- residency(対応型のみ override)---
    [[nodiscard]] virtual bool SupportsBulkEviction() const { return false; }
    virtual void EvictBulk() {}                          // CPU bulk 解放(ChunkRef は保持)
    [[nodiscard]] virtual bool HasBulkResident() const { return true; }
};
```

bulk へのアクセスは Span を毎回引く(生ポインタを保持しない)— v1 流儀を契約に昇格。

### C#(ZenManaged)

**型名は C++ と揃える**(同じ概念を境界の両側で別名にしない)。`ResPrefab` は C++ のリソース型名そのまま。

```csharp
[ZnProperty] public ResPrefab Boss;               // hard: 自動ロード・閉包に入る・ロード済み保証
[ZnProperty] public ResourceId<ResPrefab> Wave; // soft: 明示ロード・閉包に入らない

public readonly struct ResourceId<T> where T : IResourceType
{
    public bool IsValid { get; }          // 参照が設定されているか(≠ ロード済み)
    public ResourceState GetState();
    public ZLoadRequest LoadAsync();
    public bool TryGet(out T resource);   // ロード済みなら取り出す
}
// ZLoadRequest: IsComplete / HasFailures / OnCompleted(Action) — request の薄いミラー
```

**hard が無印なのは、意味論が非対称だから**。hard は常に値があり(閉包に入っている)、soft は無いかも
しれない(= optional)。optional の側だけに印を付ける。ただし hard でも**未割り当てのフィールドは空** —
これはオーサリングの誤りで、soft の「まだロードされていない」という正常な実行時状態とは区別する。

#### ピンを持つのは値ではなく**フィールドスロット**

C# には決定的破棄が無いので、値のコピー/破棄で参照カウントを維持できない。そこで:

- C# 側の struct は `{low, high}` の自明な値のまま。**ローカルにコピーしても何もピンしない**
- ピンを持つのは `[ZnProperty]` フィールドの**スロット**(実体は native 側の `TResourcePtr`)。
  取得も解放もエンジンが行う — スクリプトは寿命コードを 1 行も書かない
- 既存の専用経路(`ComponentGetResourceRef` / `ComponentSetResourceRef` = 「所有ハンドルのため
  生バイト書き込み禁止」)がそのまま使える。新しい機構ではない
- soft は未ロードでも成立するので、スロットは **Ready 昇格時に遅れてピンを取る**
  (`ResourceManager` の ready リスナが通知点)

明示的な `Dispose` / `Release` をスクリプトに要求しない — 書き忘れと二重解放が必ず起きるため。
フィールドに入っていない動的な参照(実行時に id が決まる)だけは明示ピンが要るが、必要になってから足す。

なお C# の `ResPrefab` は借用参照ではない。**所有はスロットが持っている**(C++ の `TResourcePtr<T>` に
相当する重さがあり、見た目が軽いのは実体を native 側へ隠せているからにすぎない)。

#### ミラーは生成する(手で写さない)

`ResourceKind`(= C++ `Res*::kTypeId` の写し)を手書きで保つのは「二つ目の真実」で、`PrefabCooker` が
立てている原則(「cooked の意味論の真実は C++ の TypeInfo ただ 1 つ」)に反する。登録済みリソース型から
生成する。

---

## 4. フレーム内の位置(EngineLoop 契約)

```
Tick 冒頭       : PumpLoads()        … 正本登録+状態遷移+リクエスト発火(FrameBegin より前)
FrameBegin〜    : ゲーム/物理/描画(新正本が同フレームで見える)
フレーム末      : CollectGarbage()   … 参照ゼロ非正本の回収
```

ローダスレッド: ファイル読み+decode のみ。TaskSystem は使わない(IO 占有回避)。

---

## 5. ワークフロー

### W1: エディタ配置 → 表示(cook-on-resolve)

```
エディタ: 配置/変更 → cook(atomic publish)→ RegisterAssetPath(IPC)
ランタイム: RegisterAssetPath → binder の単一入口(typeId ルーティング)
          → binder: Load({id}) を発行 or TryGet → fallback で描き始め、
            ReadyWithHardDeps で完成(依存は行グラフが自動 fan-out)
```

### W2: プリロード/レベルロード(一次経路)

```cpp
auto request = resources.Load({ levelId });   // 既定 = WithHardDependencies

// A: ロード画面
request->OnCompleted([&]{ if (request->HasFailures()) { /* 診断 */ } SpawnLevel(); });
// B: 同期(ツール/テスト)
request->Wait();
```

完了 = レベル + Hard 閉包(メッシュ・マテリアル・テクスチャ・物理シェイプ)が全部 Ready。
「Material は Ready だが Texture がまだ」という状態は API 上 `PayloadReady` として観測できる。
Soft(サウンド等)は完了を妨げず、必要時に `Resolve()` / `LoadAsync()`。

### W3: ホットリロード

```
エディタ: 再 cook(atomic publish。失敗 = 旧 product 残存)→ RegisterAssetPath
ランタイム(PumpLoads 内で 1 トランザクション):
  auto detached = resources.Reload(id);
  → binder が detached を型別に再結線 → GPU 実体は bridge が retire/遅延破棄
依存の増減は新 product の ImportMap から自動追従(逆引き索引も Reload 内で巻き戻し)
```

### W4: residency(CPU bulk)

```
Load → PayloadReady → bridge が GPU upload → fence 完了 → bridge: EvictCpuBulk(id)
再必要(device loss / CPU 読み): EnsureCpuBulk({id}) → 完了で bridge が再 upload
```

導入順: ResTexture → ResStaticMesh。

### W5: 失敗の意味論

| 事象 | 行の状態 | 消費側 |
|---|---|---|
| 索引未登録 / 破損 / 型不一致 | FailedSelf(negative cache) | 空 ptr / request 失敗計上 |
| Hard 閉包内に FailedSelf | FailedDependency | request 失敗計上(ForEachFailure で内訳) |
| RegisterAssetPath 再送 | negative cache 解除 → Unknown | 再試行が透過的に成功し得る |

fallback(既定マテリアル等)は**消費側の関心**(manager は placeholder を作らない)。

### W6: シャットダウン

参照が残る Resource は zombie(owner=null)化して最後の Release が delete
(World の component が manager より長生きしても安全 — v1 で検証済みの意味論を再実装)。

---

## 6. 実装順(本体 §10 の N3 の内訳)

互換レイヤを作らないので、**新 ResourceManager を実装 → 呼び出し側(binder / EngineLoop /
tests / C# interop)を一括で載せ替え → 旧 API を削除**、を 1 マイルストーンで行う。

```
N3a  行状態機械 + Load/TryGet/LoadSync/AddProcedural(依存 fan-out は現行 Imports=全 Hard で駆動)
N3b  Reload(binder の再結線経路を新 API へ)
N3c  RefKind 対応(ImportMap 導入後: Soft 除外・TResourceId)
N3d  EvictCpuBulk / EnsureCpuBulk(ResTexture → ResStaticMesh)
N3e  C# ZAssetId / ZAssetRef / ZLoadRequest
```

## 7. Open Questions(API 層)

1. `ReadyWithHardDeps` の先、GPU upload 完了(GpuReady)まで request で待てるべきか。
   現案: 待てない(GPU は bridge の関心。ロード画面がフレーム数で吸収)。
2. `EnsureCpuBulk` のハンドルを ResourceLoadRequest と共用するか専用型か(現案: 共用)。
3. `Wait()` 中のローダスレッド枯渇対策(ポンプで足りる想定。大規模レベルで実測してから)。
4. `AssetId` 強型の導入範囲 — envelope/wire(16B Guid)は不変のまま、C++/C# の API 面だけ
   強型化する(現案)。エディタ C# の既存 AssetId 型との統一。
```
