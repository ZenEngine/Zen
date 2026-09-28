// エフェクト GPU シミュレーションの骨格(Docs/Design/EffectSystem.md §3-1。v0 =「状態を更新」方式 1 本)。
// cook が生成するカーネル(Effect の Part ごとに 1 翻訳単位)がこのモジュールを import し、属性の load/store と
// モジュール呼び出しだけを生成して、リスト管理・spawn 個数計算・引数書き込みはここを呼ぶ。モジュールの作者は読まなくてよい。
//
// フレームの順序(RenderGraph 上で 1 本の連鎖):
//   Spawn(1 スレッド)→ Update(indirect)→ Init(indirect)→ Finalize(1 スレッド)→ Evaluate(indirect)→ Draw(indirect)
//   - Update は現 alive 列(parity)を読み、生存者を次 alive 列(1 - parity)へ詰める。寿命切れは dead へ返す。
//   - Spawn は spawner ごとに「何個・いつ」を決める(出生時刻 = フレーム [t0, t1) の中の本当の時刻。Burst は発火時刻、
//     Rate / PerDistance は端数の繰り越しから求めた時刻。フレーム内に複数回の Burst があれば全部)。
//   - Init は dead から確保し、出生時刻の変換で初期化したあと、出生からフレーム末までの残り時間だけ Update を回して
//     (年齢と運動をそろえる)次 alive 列へ足す。残り時間で寿命が尽きた粒は表示せず、Finalize が dead へ返す。
//   - Finalize は次 alive 列の数から Evaluate / Draw の引数を書く。Evaluate は表示値を詰めた順(= instance id)に書く。
//   - parity はランタイムがフレームごとに反転する(frameIndex & 1)。
module "ZnShaders.Effects.EffectSimulation";

import ZnShaders.Effects.EffectModule;

// ---------------------------------------------------------------------------------------------
// ランタイムとの ABI(E1 で C++ 側に同じレイアウトを置く)
// ---------------------------------------------------------------------------------------------

public struct EffectDispatchConstants
{
    public float4x4 localToWorld;
    public float4x4 prevLocalToWorld;
    public float4x4 viewProj;
    public float4x4 invViewProj;

    public uint particleBuffer; // RW: 保存属性(Birth + State)の SoA
    public uint displayBuffer;  // RW: 表示値の SoA(詰めた順)
    public uint listBuffer;     // RW: カウンタ + alive ×2 + dead
    public uint argsBuffer;     // RW: indirect 引数

    public uint paramBuffer;    // R : パラメータ領域(spawner 表 + モジュールのパラメータ + ランプ)
    public uint inputBuffer;    // R : インスタンスの Inputs
    public uint depthTexture;   // R : シーン深度(0xFFFFFFFF = 無し)
    public uint capacity;

    public float time;          // Effect 時刻(このフレーム末)
    public float deltaTime;
    public uint frameIndex;
    public uint parity;         // 現 alive 列(0/1)

    public uint seed;           // Effect インスタンスの seed
    public uint depthWidth;
    public uint depthHeight;
    public uint spawnEnabled;   // 0 = 新しい粒を生まない(生きている粒は寿命まで残る)

    public uint channelBuffer;      // RW: Channel(全 Channel × 二重バッファ)。無ければ 0xFFFFFFFF
    public uint channelCount;
    public uint channelCapacity;    // Channel ごとの容量(v0 は Effect で共通)
    public uint channelWriteParity; // このフレームに書く側(読む側 = 1 - これ = 前フレームに書かれた分)

    public uint maxGeneration;      // イベントの連鎖の深さの上限
    public uint channelClearAll;    // 1 = 両方の領域を空にする(初回・作り直し直後)
    public uint inputBase;          // この Part が読む Input ブロックの先頭(参照から展開した Part。EffectSystem.md §1-1)
    public uint pad2;

    // Mesh Renderer の indexed draw の引数(枠 0..3)に書くインデックス数(0 = 枠は使わない)。Finalize が alive と組にする。
    public uint meshDrawIndexCount0;
    public uint meshDrawIndexCount1;
    public uint meshDrawIndexCount2;
    public uint meshDrawIndexCount3;

    // Ribbon Renderer(EffectRibbonSortMain): 並びを書く RW バッファ(無ければ 0xFFFFFFFF)と、保存属性 SoA の UniqueId / RibbonId の先頭。
    public uint ribbonBuffer;
    public uint storedUniqueIdOffset;
    public uint storedRibbonIdOffset; // 0xFFFFFFFF = RibbonId 無し(全部 1 本の帯)
    public uint pad3;

    // 奥行きソート(EffectSortKeysMain / EffectSortLocalMain / EffectSortGlobalMain)。sortBuffer = uint2(鍵, 表示番号)× sortCount。
    public uint sortBuffer;
    public uint sortCount;          // 2 の冪(≥ EFFECT_SORT_BLOCK。capacity を切り上げた数)
    public uint sortK;              // bitonic の段(0 = ブロック内の完全ソート)
    public uint sortJ;              // bitonic の比較距離(大域パス)
    public uint sortPositionOffset; // 表示属性 Position の先頭(鍵 = 視線方向の奥行き)
    public uint pad4;
    public uint pad5;
    public uint pad6;
};

// Pass 定数(b2。b0 は 36 dword までの root constants、b1 は View 定数 — ShaderConstantSlot.h)。
public ConstantBuffer<EffectDispatchConstants> gEffect : register(b2);

// list buffer のレイアウト(uint 単位)
public static const uint EFFECT_LIST_ALIVE_COUNT0 = 0;
public static const uint EFFECT_LIST_ALIVE_COUNT1 = 1;
public static const uint EFFECT_LIST_DEAD_COUNT = 2;
public static const uint EFFECT_LIST_SPAWN_COUNT = 3;
public static const uint EFFECT_LIST_NEXT_UNIQUE_ID = 4;
public static const uint EFFECT_LIST_SPAWN_BASE_ID = 5;
public static const uint EFFECT_LIST_STILLBORN_COUNT = 6; // 生まれたフレームのうちに寿命が尽きた粒の数(Finalize が dead へ返す)
public static const uint EFFECT_LIST_SPAWNER_STATE = 16; // float ×EFFECT_MAX_SPAWNERS(端数の繰り越し)
public static const uint EFFECT_LIST_SPAWNER_START = 24; // このフレームに spawner s が生んだ範囲の先頭(Init が逆引きする)
public static const uint EFFECT_LIST_SPAWNER_COUNT = 32; // 同・個数
public static const uint EFFECT_LIST_SPAWNER_FIRST = 40; // 同・最初の粒の出生時刻(float・Effect 時刻)
public static const uint EFFECT_LIST_SPAWNER_STEP = 48;  // 同・group 個ごとの出生時刻の間隔(float・秒)
public static const uint EFFECT_LIST_SPAWNER_GROUP = 56; // 同・同じ時刻に生まれる個数(Burst の 1 回ぶん・イベント 1 件ぶん)
public static const uint EFFECT_LIST_HEADER_WORDS = 64;
// リストの本体: alive ×2 → dead → stillborn(各 capacity 語)

// args buffer のレイアウト(uint 単位。各 16B 境界)
public static const uint EFFECT_ARGS_UPDATE = 0;   // dispatch x,y,z
public static const uint EFFECT_ARGS_INIT = 4;     // dispatch x,y,z
public static const uint EFFECT_ARGS_EVALUATE = 8; // dispatch x,y,z
public static const uint EFFECT_ARGS_DRAW = 12;    // vertexCountPerInstance, instanceCount, startVertex, startInstance
// Mesh Renderer の indexed draw(枠 i = EFFECT_ARGS_MESH_DRAW + i × 8): indexCountPerInstance, instanceCount, startIndex,
// baseVertex, startInstance(5 語。枠は 32B 境界)。枠は 1 Part あたり 4 つ(cook が drawSlot を振る)。
public static const uint EFFECT_ARGS_MESH_DRAW = 16;
public static const uint EFFECT_ARGS_MESH_DRAW_STRIDE = 8;
public static const uint EFFECT_MAX_MESH_DRAWS = 4;
// Ribbon Renderer の draw(6 頂点 × 区間数。EffectRibbonSortMain が書く)。
public static const uint EFFECT_ARGS_RIBBON_DRAW = 48;
public static const uint EFFECT_ARGS_WORDS = 52;

// 奥行きソート: 1 グループが groupshared で並べるブロックの大きさ(スレッド数 × 2)。
public static const uint EFFECT_SORT_BLOCK = 2048;
public static const uint EFFECT_SORT_THREADS = 1024;
public static const uint EFFECT_SORT_KEY_PAD = 0xFFFFFFFFu; // 死んでいる枠(並びの末尾へ)

// リボンの並び(EffectSprite.slang の EFFECT_RIBBON_* と一致)。1 Part の粒は 2048 まで(1 グループで並べ替える)。
public static const uint EFFECT_RIBBON_MAX = 2048;
public static const uint EFFECT_RIBBON_SORT_THREADS = 1024;
public static const uint EFFECT_RIBBON_HEADER_BYTES = 16;
public static const uint EFFECT_RIBBON_ENTRY_BYTES = 16;

public static const uint EFFECT_GROUP_SIZE = 64;

// param buffer の先頭 = spawner 表
public static const uint EFFECT_MAX_SPAWNERS = 8;
public static const uint EFFECT_SPAWNER_WORDS = 8;      // kind, a, b, c, d, e, f, g
public static const uint EFFECT_SPAWNER_TABLE_BYTES = 16 + EFFECT_MAX_SPAWNERS * EFFECT_SPAWNER_WORDS * 4;

public static const uint EFFECT_SPAWNER_NONE = 0;
public static const uint EFFECT_SPAWNER_RATE = 1;        // a = 個/秒
public static const uint EFFECT_SPAWNER_BURST = 2;       // a = 個数, b = 時刻(秒), c = 繰り返し周期(0 = 1 回)
public static const uint EFFECT_SPAWNER_PER_DISTANCE = 3; // a = 間隔(m)
public static const uint EFFECT_SPAWNER_FROM_CHANNEL = 4; // a = Channel 番号, b = イベント 1 件あたりの個数

// ---------------------------------------------------------------------------------------------
// バッファアクセス
// ---------------------------------------------------------------------------------------------

public RWByteAddressBuffer EffectParticles() { return (DescriptorHandle<RWByteAddressBuffer>)gEffect.particleBuffer; }
public RWByteAddressBuffer EffectDisplay() { return (DescriptorHandle<RWByteAddressBuffer>)gEffect.displayBuffer; }
public RWByteAddressBuffer EffectLists() { return (DescriptorHandle<RWByteAddressBuffer>)gEffect.listBuffer; }
public RWByteAddressBuffer EffectArgs() { return (DescriptorHandle<RWByteAddressBuffer>)gEffect.argsBuffer; }
public ByteAddressBuffer EffectParamBuffer() { return (DescriptorHandle<ByteAddressBuffer>)gEffect.paramBuffer; }
public ByteAddressBuffer EffectInputBuffer() { return (DescriptorHandle<ByteAddressBuffer>)gEffect.inputBuffer; }

public float EffectParamFloat(uint offset) { return asfloat(EffectParamBuffer().Load(offset)); }
public float2 EffectParamFloat2(uint offset) { return asfloat(EffectParamBuffer().Load2(offset)); }
public float3 EffectParamFloat3(uint offset) { return asfloat(EffectParamBuffer().Load3(offset)); }
public float4 EffectParamFloat4(uint offset) { return asfloat(EffectParamBuffer().Load4(offset)); }
public uint EffectParamUint(uint offset) { return EffectParamBuffer().Load(offset); }
public int EffectParamInt(uint offset) { return asint(EffectParamBuffer().Load(offset)); }
public bool EffectParamBool(uint offset) { return EffectParamBuffer().Load(offset) != 0u; }
public FloatRamp EffectParamFloatRamp(uint offset) { FloatRamp r; r.zfxBuffer = gEffect.paramBuffer; r.zfxOffset = offset; return r; }
public EffectChannel EffectParamChannel(uint offset) { EffectChannel c; c.zfxIndex = EffectParamBuffer().Load(offset); return c; }
public ColorRamp EffectParamColorRamp(uint offset) { ColorRamp r; r.zfxBuffer = gEffect.paramBuffer; r.zfxOffset = offset; return r; }

// Input は Part の Input ブロックからの相対オフセット(生成コードは参照先のレイアウトのまま = 展開先に依らない)。
public float EffectInputFloat(uint offset) { return asfloat(EffectInputBuffer().Load(gEffect.inputBase + offset)); }
public float2 EffectInputFloat2(uint offset) { return asfloat(EffectInputBuffer().Load2(gEffect.inputBase + offset)); }
public float3 EffectInputFloat3(uint offset) { return asfloat(EffectInputBuffer().Load3(gEffect.inputBase + offset)); }
public float4 EffectInputFloat4(uint offset) { return asfloat(EffectInputBuffer().Load4(gEffect.inputBase + offset)); }
public uint EffectInputUint(uint offset) { return EffectInputBuffer().Load(gEffect.inputBase + offset); }
public int EffectInputInt(uint offset) { return asint(EffectInputBuffer().Load(gEffect.inputBase + offset)); }
public bool EffectInputBool(uint offset) { return EffectInputBuffer().Load(gEffect.inputBase + offset) != 0u; }

// 属性 SoA(offset = 属性の先頭 + 要素番号 × 要素サイズ。cook が計算して定数で渡す)
public float EffectLoadFloat(RWByteAddressBuffer b, uint offset) { return asfloat(b.Load(offset)); }
public float2 EffectLoadFloat2(RWByteAddressBuffer b, uint offset) { return asfloat(b.Load2(offset)); }
public float3 EffectLoadFloat3(RWByteAddressBuffer b, uint offset) { return asfloat(b.Load3(offset)); }
public float4 EffectLoadFloat4(RWByteAddressBuffer b, uint offset) { return asfloat(b.Load4(offset)); }
public uint EffectLoadUint(RWByteAddressBuffer b, uint offset) { return b.Load(offset); }
public void EffectStoreFloat(RWByteAddressBuffer b, uint offset, float v) { b.Store(offset, asuint(v)); }
public void EffectStoreFloat2(RWByteAddressBuffer b, uint offset, float2 v) { b.Store2(offset, asuint(v)); }
public void EffectStoreFloat3(RWByteAddressBuffer b, uint offset, float3 v) { b.Store3(offset, asuint(v)); }
public void EffectStoreFloat4(RWByteAddressBuffer b, uint offset, float4 v) { b.Store4(offset, asuint(v)); }
public void EffectStoreUint(RWByteAddressBuffer b, uint offset, uint v) { b.Store(offset, v); }

// ---------------------------------------------------------------------------------------------
// リスト
// ---------------------------------------------------------------------------------------------

uint AliveCountWord(uint parity) { return parity == 0u ? EFFECT_LIST_ALIVE_COUNT0 : EFFECT_LIST_ALIVE_COUNT1; }
uint AliveBaseWord(uint parity) { return EFFECT_LIST_HEADER_WORDS + parity * gEffect.capacity; }
uint DeadBaseWord() { return EFFECT_LIST_HEADER_WORDS + 2u * gEffect.capacity; }
uint StillbornBaseWord() { return EFFECT_LIST_HEADER_WORDS + 3u * gEffect.capacity; }

public uint EffectAliveCount(uint parity) { return EffectLists().Load(AliveCountWord(parity) * 4u); }
public uint EffectAliveIndex(uint parity, uint i) { return EffectLists().Load((AliveBaseWord(parity) + i) * 4u); }

public void EffectPushAlive(uint parity, uint index)
{
    public uint slot;
    EffectLists().InterlockedAdd(AliveCountWord(parity) * 4u, 1u, slot);
    EffectLists().Store((AliveBaseWord(parity) + slot) * 4u, index);
}

public void EffectPushDead(uint index)
{
    public uint slot;
    EffectLists().InterlockedAdd(EFFECT_LIST_DEAD_COUNT * 4u, 1u, slot);
    EffectLists().Store((DeadBaseWord() + slot) * 4u, index);
}

// 生まれたフレームのうちに寿命が尽きた粒(Init から。dead への返却は Finalize が 1 スレッドで行う —
// Init の間は dead から取り出している最中なので、同じ列へ並行して戻すと取り出しと食い違う)。
public void EffectPushStillborn(uint index)
{
    public uint slot;
    EffectLists().InterlockedAdd(EFFECT_LIST_STILLBORN_COUNT * 4u, 1u, slot);
    EffectLists().Store((StillbornBaseWord() + slot) * 4u, index);
}

// Spawn が確保数を dead 数以下に抑えているので、ここでは必ず取れる。
public uint EffectPopDead()
{
    public uint previous;
    EffectLists().InterlockedAdd(EFFECT_LIST_DEAD_COUNT * 4u, 0xFFFFFFFFu, previous);
    return EffectLists().Load((DeadBaseWord() + previous - 1u) * 4u);
}

// 変換の原点(ワールド)。行列の要素の並びに依存しないよう、原点を変換して取る。
public float3 EffectOrigin(float4x4 m) { return mul(m, float4(0.0, 0.0, 0.0, 1.0)).xyz; }

uint GroupCount(uint n) { return (n + EFFECT_GROUP_SIZE - 1u) / EFFECT_GROUP_SIZE; }

void WriteDispatchArgs(uint word, uint threads)
{
    EffectArgs().Store3(word * 4u, uint3(GroupCount(threads), 1u, 1u));
}

// ---------------------------------------------------------------------------------------------
// 固定カーネルの本体(生成側の entry が呼ぶ)
// ---------------------------------------------------------------------------------------------

// 初期化(capacity スレッド): dead = 全部、他は 0。
public void EffectResetMain(uint thread)
{
    const uint cap = gEffect.capacity;
    if (thread < cap)
    {
        EffectLists().Store((DeadBaseWord() + thread) * 4u, cap - 1u - thread);
    }
    if (thread < EFFECT_LIST_HEADER_WORDS)
    {
        EffectLists().Store(thread * 4u, thread == EFFECT_LIST_DEAD_COUNT ? cap : 0u);
    }
    if (thread < EFFECT_ARGS_WORDS)
    {
        EffectArgs().Store(thread * 4u, 0u);
    }
}

// 個数と出生時刻の計画(1 スレッド)。spawner 表はパラメータ領域の先頭(値の変更は再コンパイル不要)。
// spawner s が生む粒 k(0 始まり)の出生時刻 = first(s) + floor(k / group(s)) × step(s)。Init がこれで逆引きする。
//   Rate        : 端数 c0 から、累積が次の整数に達する時刻。k 番目 = t0 + (k + 1 - c0) / rate
//   PerDistance : 同じく移動距離で。フレーム内は等速とみなし、距離の割合を時刻の割合にする
//   Burst       : 発火時刻 b + k·c のうち t1 より前のもの全部 −(これまでに出した回数)。回数は spawner の状態に持つ
//                 (フレーム境界の丸めでどちらのフレームに入っても、1 回ずつしか数えない)。1 回 = count 個が同時刻
//   FromChannel : 前フレームのイベントから。出生時刻はフレームの頭(t0)
public void EffectSpawnMain()
{
    const ByteAddressBuffer params = EffectParamBuffer();
    RWByteAddressBuffer lists = EffectLists();
    const uint spawnerCount = min(params.Load(0), EFFECT_MAX_SPAWNERS);
    const float t1 = gEffect.time;
    const float dt = gEffect.deltaTime;
    const float t0 = t1 - dt;

    uint counts[EFFECT_MAX_SPAWNERS];
    float firsts[EFFECT_MAX_SPAWNERS];
    float steps[EFFECT_MAX_SPAWNERS];
    uint groups[EFFECT_MAX_SPAWNERS];
    for (uint s = 0u; s < EFFECT_MAX_SPAWNERS; ++s)
    {
        counts[s] = 0u;
        firsts[s] = t0;
        steps[s] = 0.0;
        groups[s] = 1u;
    }
    for (uint s = 0u; s < spawnerCount; ++s)
    {
        const uint base = 16u + s * EFFECT_SPAWNER_WORDS * 4u;
        const uint kind = params.Load(base);
        const float a = asfloat(params.Load(base + 4u));
        const float b = asfloat(params.Load(base + 8u));
        const float c = asfloat(params.Load(base + 12u));
        const uint stateOffset = (EFFECT_LIST_SPAWNER_STATE + s) * 4u;
        float carry = asfloat(lists.Load(stateOffset));
        uint n = 0u;
        if (kind == EFFECT_SPAWNER_RATE)
        {
            const float rate = max(a, 0.0);
            const float c0 = carry;
            carry += rate * dt;
            n = uint(floor(carry));
            carry -= float(n);
            if (rate > 0.0)
            {
                firsts[s] = t0 + (1.0 - c0) / rate;
                steps[s] = 1.0 / rate;
            }
        }
        else if (kind == EFFECT_SPAWNER_BURST)
        {
            // 発火時刻 b + k·c(c > 0 なら繰り返し。c = 0 なら b の 1 回だけ)。t1 までに起きるべき回数と、
            // これまでに出した回数(状態 = carry に通し番号で持つ)の差だけ今フレームに出す = 周期がフレームより短ければ
            // 複数回、境界ちょうどの発火も丸めでどちらのフレームに入るかにかかわらず 1 回だけ。
            const uint emitted = uint(carry);
            uint due = 0u;
            if (t1 > b)
            {
                due = c > 0.0 ? uint(floor((t1 - b) / c)) + 1u : 1u;
                if (c > 0.0 && b + float(due - 1u) * c >= t1)
                {
                    due -= 1u; // 丸めで t1 ちょうど以降の発火を数えていたら外す(半開区間)
                }
            }
            const uint fires = due > emitted ? due - emitted : 0u;
            carry = float(max(due, emitted));
            const uint perFire = uint(max(a, 0.0));
            n = fires * perFire;
            firsts[s] = b + float(emitted) * max(c, 0.0);
            steps[s] = max(c, 0.0);
            groups[s] = max(perFire, 1u);
        }
        else if (kind == EFFECT_SPAWNER_FROM_CHANNEL)
        {
            // 前フレームに書かれたイベント(読む側の領域)。容量を超えた分は書かれていない。
            const uint channel = uint(a);
            if (gEffect.channelBuffer != EFFECT_CHANNEL_NONE && channel < gEffect.channelCount)
            {
                RWByteAddressBuffer channels = (DescriptorHandle<RWByteAddressBuffer>)gEffect.channelBuffer;
                const uint region = zfxChannelRegion(channel, 1u - gEffect.channelWriteParity, gEffect.channelCapacity);
                const uint events = min(channels.Load(region), gEffect.channelCapacity);
                n = events * uint(max(b, 0.0));
            }
            groups[s] = max(uint(max(b, 0.0)), 1u);
        }
        else if (kind == EFFECT_SPAWNER_PER_DISTANCE)
        {
            const float3 p0 = EffectOrigin(gEffect.prevLocalToWorld);
            const float3 p1 = EffectOrigin(gEffect.localToWorld);
            const float spacings = a > 1e-6 ? length(p1 - p0) / a : 0.0; // このフレームに進んだ「間隔」の数
            const float c0 = carry;
            carry += spacings;
            n = uint(floor(carry));
            carry -= float(n);
            if (spacings > 1e-6)
            {
                firsts[s] = t0 + (1.0 - c0) / spacings * dt;
                steps[s] = dt / spacings;
            }
        }
        lists.Store(stateOffset, asuint(carry));
        // playing = false で止めるのは自前の spawner だけ(イベントから生まれる粒は止めない)。
        counts[s] = (gEffect.spawnEnabled != 0u || kind == EFFECT_SPAWNER_FROM_CHANNEL) ? n : 0u;
    }

    // 空きスロット(dead 数)で先頭から切り詰め(早く生まれる粒を残す)、spawner ごとの範囲と時刻を記録する
    // (Init が粒 → spawner → 出生時刻を逆引きする)。
    const uint dead = lists.Load(EFFECT_LIST_DEAD_COUNT * 4u);
    uint total = 0u;
    for (uint s = 0u; s < EFFECT_MAX_SPAWNERS; ++s)
    {
        const uint n = min(counts[s], dead - total);
        lists.Store((EFFECT_LIST_SPAWNER_START + s) * 4u, total);
        lists.Store((EFFECT_LIST_SPAWNER_COUNT + s) * 4u, n);
        lists.Store((EFFECT_LIST_SPAWNER_FIRST + s) * 4u, asuint(firsts[s]));
        lists.Store((EFFECT_LIST_SPAWNER_STEP + s) * 4u, asuint(steps[s]));
        lists.Store((EFFECT_LIST_SPAWNER_GROUP + s) * 4u, groups[s]);
        total += n;
    }
    const uint parity = gEffect.parity;
    const uint next = 1u - parity;
    const uint alive = lists.Load(AliveCountWord(parity) * 4u);

    const uint baseId = lists.Load(EFFECT_LIST_NEXT_UNIQUE_ID * 4u);
    lists.Store(EFFECT_LIST_SPAWN_BASE_ID * 4u, baseId);
    lists.Store(EFFECT_LIST_NEXT_UNIQUE_ID * 4u, baseId + total);
    lists.Store(EFFECT_LIST_SPAWN_COUNT * 4u, total);
    lists.Store(EFFECT_LIST_STILLBORN_COUNT * 4u, 0u);
    lists.Store(AliveCountWord(next) * 4u, 0u);

    WriteDispatchArgs(EFFECT_ARGS_UPDATE, alive);
    WriteDispatchArgs(EFFECT_ARGS_INIT, total);
}

public uint EffectSpawnCount() { return EffectLists().Load(EFFECT_LIST_SPAWN_COUNT * 4u); }

// 粒ごとに固定の乱数鍵(フレームで変わらない)。乱数範囲パラメータと Init / Evaluate の ctx.rng の元。
public EffectRandom EffectBirthRandom(uint uniqueId)
{
    public EffectRandom r;
    r.key = EffectHashCombine(gEffect.seed, uniqueId);
    return r;
}

// Init の準備: i 番目に生まれる粒の Context(モジュールごとの salt は生成側が上書きする)。
// 出生時刻は Spawn が spawner ごとに決めた計画から引く(フレーム内の本当の時刻)。変換はその時刻で前フレームとの間を補間する。
public InitContext EffectMakeInitContext(uint i, uint spawnCount)
{
    InitContext ctx;
    const float t1 = gEffect.time;
    const float dt = gEffect.deltaTime;
    const float t0 = t1 - dt;
    float birthTime = t0;
    ctx.uniqueId = EffectLists().Load(EFFECT_LIST_SPAWN_BASE_ID * 4u) + i;
    ctx.spawnIndex = i;
    ctx.spawnCount = spawnCount;
    ctx.rng.key = EffectHashCombine(gEffect.seed, ctx.uniqueId);
    ctx.fromEvent = false;
    ctx.sourceEvent = (EffectEvent)0;
    uint generation = 0u;

    // この粒を生んだ spawner(出生時刻と、FromChannel ならきっかけのイベントを引く)。
    const ByteAddressBuffer params = EffectParamBuffer();
    const uint spawnerCount = min(params.Load(0), EFFECT_MAX_SPAWNERS);
    for (uint s = 0u; s < spawnerCount; ++s)
    {
        const uint start = EffectLists().Load((EFFECT_LIST_SPAWNER_START + s) * 4u);
        const uint n = EffectLists().Load((EFFECT_LIST_SPAWNER_COUNT + s) * 4u);
        if (i < start || i >= start + n)
        {
            continue;
        }
        const float first = asfloat(EffectLists().Load((EFFECT_LIST_SPAWNER_FIRST + s) * 4u));
        const float step = asfloat(EffectLists().Load((EFFECT_LIST_SPAWNER_STEP + s) * 4u));
        const uint group = max(EffectLists().Load((EFFECT_LIST_SPAWNER_GROUP + s) * 4u), 1u);
        birthTime = first + float((i - start) / group) * step;
        const uint base = 16u + s * EFFECT_SPAWNER_WORDS * 4u;
        if (params.Load(base) == EFFECT_SPAWNER_FROM_CHANNEL && gEffect.channelBuffer != EFFECT_CHANNEL_NONE)
        {
            const uint channel = uint(asfloat(params.Load(base + 4u)));
            const uint perEvent = max(uint(asfloat(params.Load(base + 8u))), 1u);
            const uint eventIndex = (i - start) / perEvent;
            const uint region = zfxChannelRegion(channel, 1u - gEffect.channelWriteParity, gEffect.channelCapacity);
            RWByteAddressBuffer channels = (DescriptorHandle<RWByteAddressBuffer>)gEffect.channelBuffer; // UAV index
            ctx.sourceEvent = zfxLoadEvent(channels,
                region + EFFECT_CHANNEL_HEADER_BYTES + eventIndex * EFFECT_EVENT_BYTES, generation);
            ctx.fromEvent = true;
        }
        break;
    }

    // 丸めで区間の外へ出ないように [t0, t1] へ収める。
    birthTime = clamp(birthTime, t0, t1);
    const float fraction = dt > 0.0 ? saturate((birthTime - t0) / dt) : 1.0;
    ctx.time = birthTime;
    ctx.deltaTime = dt;
    ctx.spawnFraction = fraction;
    ctx.localToWorld = gEffect.prevLocalToWorld + (gEffect.localToWorld - gEffect.prevLocalToWorld) * fraction;
    const float3 p0 = EffectOrigin(gEffect.prevLocalToWorld);
    const float3 p1 = EffectOrigin(gEffect.localToWorld);
    ctx.emitterVelocity = dt > 0.0 ? (p1 - p0) / dt : float3(0.0, 0.0, 0.0);
    ctx.zfxChannels = EffectMakeChannelWriter(generation);
    return ctx;
}

public zfxChannelWriter EffectMakeChannelWriter(uint generation)
{
    zfxChannelWriter w;
    w.buffer = gEffect.channelBuffer;
    w.count = gEffect.channelCount;
    w.capacity = gEffect.channelCapacity;
    w.writeParity = gEffect.channelWriteParity;
    w.generation = generation;
    w.maxGeneration = gEffect.maxGeneration;
    return w;
}

public UpdateContext EffectMakeUpdateContext(uint uniqueId, uint generation)
{
    return EffectMakeUpdateContextFor(uniqueId, generation, gEffect.deltaTime);
}

// 生まれたフレームの残り時間だけ回す Update(Init から。deltaTime = 出生からフレーム末まで)。
public UpdateContext EffectMakeUpdateContextFor(uint uniqueId, uint generation, float deltaTime)
{
    UpdateContext ctx;
    ctx.time = gEffect.time;
    ctx.deltaTime = deltaTime;
    ctx.frameIndex = gEffect.frameIndex;
    ctx.localToWorld = gEffect.localToWorld;
    ctx.rng.key = EffectHashCombine(EffectHashCombine(gEffect.seed, uniqueId), gEffect.frameIndex);
    ctx.scene.viewProj = gEffect.viewProj;
    ctx.scene.invViewProj = gEffect.invViewProj;
    ctx.scene.zfxDepthTexture = gEffect.depthTexture;
    ctx.scene.depthWidth = gEffect.depthWidth;
    ctx.scene.depthHeight = gEffect.depthHeight;
    ctx.zfxChannels = EffectMakeChannelWriter(generation);
    return ctx;
}

public EvaluateContext EffectMakeEvaluateContext(uint uniqueId)
{
    EvaluateContext ctx;
    ctx.time = gEffect.time;
    ctx.localToWorld = gEffect.localToWorld;
    ctx.rng.key = EffectHashCombine(gEffect.seed, uniqueId);
    return ctx;
}

// モジュールインスタンスの salt を鍵へ混ぜる(並べ替えても乱数が変わらないよう、salt は Guid 由来)。
public EffectRandom EffectSaltRandom(EffectRandom rng, uint salt)
{
    public EffectRandom r;
    r.key = EffectHashCombine(rng.key, salt);
    return r;
}

// フレームの頭(Channel ごとに 1 スレッド): このフレームに書く側の領域を空にする(初回は両方)。
public void EffectChannelBeginMain(uint thread)
{
    if (gEffect.channelBuffer == EFFECT_CHANNEL_NONE || thread >= gEffect.channelCount)
    {
        return;
    }
    RWByteAddressBuffer channels = (DescriptorHandle<RWByteAddressBuffer>)gEffect.channelBuffer;
    const uint write = zfxChannelRegion(thread, gEffect.channelWriteParity, gEffect.channelCapacity);
    channels.Store4(write, uint4(0u, 0u, 0u, 0u));
    if (gEffect.channelClearAll != 0u)
    {
        const uint read = zfxChannelRegion(thread, 1u - gEffect.channelWriteParity, gEffect.channelCapacity);
        channels.Store4(read, uint4(0u, 0u, 0u, 0u));
    }
}

// ---------------------------------------------------------------------------------------------
// 粒の奥行きソート(EffectSystem.md §3-2)。Evaluate の後に、表示順の粒を視線方向の奥行きで遠い順に並べた
// uint2(鍵, 表示番号)を sortBuffer に作る。描画は instance id → 表示番号を引く(表示 SoA は並べ替えない = 属性スプレッドシートや
// Ribbon は表示順のまま)。bitonic ソート: ブロック(2048)内は groupshared、ブロックを越える比較距離だけ大域パス。
// ---------------------------------------------------------------------------------------------

public RWByteAddressBuffer EffectSortBuffer() { return (DescriptorHandle<RWByteAddressBuffer>)gEffect.sortBuffer; }

/** 鍵を作る(sortCount スレッド)。鍵 = ~奥行き(非負 float のビットは単調 = 反転で遠い順)。死んでいる枠は最大値 = 末尾。 */
public void EffectSortKeysMain(uint i)
{
    if (i >= gEffect.sortCount)
    {
        return;
    }
    const uint alive = min(EffectAliveCount(1u - gEffect.parity), gEffect.capacity); // Finalize 後の alive 列
    uint key = EFFECT_SORT_KEY_PAD;
    if (i < alive)
    {
        const float3 position = asfloat(EffectDisplay().Load3(gEffect.sortPositionOffset + i * 12u));
        const float depth = max(mul(gEffect.viewProj, float4(position, 1.0)).w, 0.0); // clip w = 視線方向の距離
        key = min(~asuint(depth), EFFECT_SORT_KEY_PAD - 1u); // 生きている粒は死んでいる枠より必ず前
    }
    EffectSortBuffer().Store2(i * 8u, uint2(key, i));
}

groupshared uint2 gSortPairs[EFFECT_SORT_BLOCK];

void EffectSortCompareExchangeShared(uint local, uint partner, uint globalIndex, uint k)
{
    const bool ascending = (globalIndex & k) == 0u;
    const uint2 a = gSortPairs[local];
    const uint2 b = gSortPairs[partner];
    if ((a.x > b.x) == ascending)
    {
        gSortPairs[local] = b;
        gSortPairs[partner] = a;
    }
}

/**
* ブロック内の段(1 グループ = 2048 要素)。sortK = 0: ブロックを完全に並べる(k = 2..2048。方向は大域の番号で交互 = 後の大域の段へつながる)。
* sortK > 2048: 大域の段 k のうち比較距離 1024..1 をまとめて行う。
*/
public void EffectSortLocalMain(uint thread, uint group)
{
    RWByteAddressBuffer sort = EffectSortBuffer();
    const uint blockBase = group * EFFECT_SORT_BLOCK;
    for (uint i = thread; i < EFFECT_SORT_BLOCK; i += EFFECT_SORT_THREADS)
    {
        gSortPairs[i] = sort.Load2((blockBase + i) * 8u);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint kBegin = gEffect.sortK == 0u ? 2u : gEffect.sortK;
    const uint kEnd = gEffect.sortK == 0u ? EFFECT_SORT_BLOCK : gEffect.sortK;
    for (uint k = kBegin; k <= kEnd; k <<= 1u)
    {
        for (uint j = min(k >> 1u, EFFECT_SORT_BLOCK >> 1u); j > 0u; j >>= 1u)
        {
            for (uint i = thread; i < EFFECT_SORT_BLOCK; i += EFFECT_SORT_THREADS)
            {
                const uint partner = i ^ j;
                if (partner > i)
                {
                    EffectSortCompareExchangeShared(i, partner, blockBase + i, k);
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    for (uint i = thread; i < EFFECT_SORT_BLOCK; i += EFFECT_SORT_THREADS)
    {
        sort.Store2((blockBase + i) * 8u, gSortPairs[i]);
    }
}

/** 大域の段(比較距離 sortJ ≥ 2048。sortCount スレッド)。 */
public void EffectSortGlobalMain(uint i)
{
    const uint partner = i ^ gEffect.sortJ;
    if (i >= gEffect.sortCount || partner <= i)
    {
        return;
    }
    RWByteAddressBuffer sort = EffectSortBuffer();
    const uint2 a = sort.Load2(i * 8u);
    const uint2 b = sort.Load2(partner * 8u);
    const bool ascending = (i & gEffect.sortK) == 0u;
    if ((a.x > b.x) == ascending)
    {
        sort.Store2(i * 8u, b);
        sort.Store2(partner * 8u, a);
    }
}

groupshared uint64_t gRibbonKeys[EFFECT_RIBBON_MAX];
groupshared uint gRibbonIndex[EFFECT_RIBBON_MAX];

/**
* Ribbon Renderer の並べ替え(Evaluate の後・1 グループ 1024 スレッド)。生きている粒を(RibbonId, UniqueId)= 帯ごとの出生順に
* 並べ(bitonic)、ribbonBuffer に uint4(表示番号, 次が同じ帯か, 帯の中の番号, 帯の粒数)を書き、draw の引数 = 6 頂点 ×
* (alive - 1) 区間を書く(別の帯へまたぐ区間は頂点シェーダが退化させる)。
*/
public void EffectRibbonSortMain(uint thread)
{
    if (gEffect.ribbonBuffer == 0xFFFFFFFFu)
    {
        return;
    }
    RWByteAddressBuffer particles = EffectParticles();
    const uint parity = 1u - gEffect.parity; // Finalize 後の alive 列
    const uint alive = min(min(EffectAliveCount(parity), gEffect.capacity), EFFECT_RIBBON_MAX);
    for (uint i = thread; i < EFFECT_RIBBON_MAX; i += EFFECT_RIBBON_SORT_THREADS)
    {
        uint64_t key = ~uint64_t(0);
        if (i < alive)
        {
            const uint slot = EffectAliveIndex(parity, i);
            const uint uniqueId = particles.Load(gEffect.storedUniqueIdOffset + slot * 4u);
            const uint ribbonId = gEffect.storedRibbonIdOffset != 0xFFFFFFFFu ? particles.Load(gEffect.storedRibbonIdOffset + slot * 4u) : 0u;
            key = (uint64_t(ribbonId) << 32) | uint64_t(uniqueId);
        }
        gRibbonKeys[i] = key;
        gRibbonIndex[i] = i;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 2u; k <= EFFECT_RIBBON_MAX; k <<= 1u)
    {
        for (uint j = k >> 1u; j > 0u; j >>= 1u)
        {
            for (uint i = thread; i < EFFECT_RIBBON_MAX; i += EFFECT_RIBBON_SORT_THREADS)
            {
                const uint ixj = i ^ j;
                if (ixj > i)
                {
                    const bool ascending = (i & k) == 0u;
                    const uint64_t a = gRibbonKeys[i];
                    const uint64_t b = gRibbonKeys[ixj];
                    if ((a > b) == ascending)
                    {
                        gRibbonKeys[i] = b;
                        gRibbonKeys[ixj] = a;
                        const uint t = gRibbonIndex[i];
                        gRibbonIndex[i] = gRibbonIndex[ixj];
                        gRibbonIndex[ixj] = t;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    // 帯ごとの番号と粒数(直列。最大 2048)。
    if (thread == 0u)
    {
        RWByteAddressBuffer ribbon = (DescriptorHandle<RWByteAddressBuffer>)gEffect.ribbonBuffer;
        uint start = 0u;
        for (uint s = 0u; s < alive; ++s)
        {
            const uint ribbonId = uint(gRibbonKeys[s] >> 32);
            const bool last = (s + 1u >= alive) || (uint(gRibbonKeys[s + 1u] >> 32) != ribbonId);
            if (last)
            {
                const uint count = s - start + 1u;
                for (uint t = start; t <= s; ++t)
                {
                    ribbon.Store4(EFFECT_RIBBON_HEADER_BYTES + t * EFFECT_RIBBON_ENTRY_BYTES,
                        uint4(gRibbonIndex[t], t < s ? 1u : 0u, t - start, count));
                }
                start = s + 1u;
            }
        }
        const uint segments = alive > 1u ? alive - 1u : 0u;
        ribbon.Store4(0u, uint4(segments, alive, 0u, 0u));
        EffectArgs().Store4(EFFECT_ARGS_RIBBON_DRAW * 4u, uint4(6u, segments, 0u, 0u));
    }
}

// Init 後(1 スレッド): 生まれたフレームのうちに寿命が尽きた粒を dead へ返し、次 alive 列の数から Evaluate / Draw の引数を書く。
public void EffectFinalizeMain()
{
    const uint stillborn = min(EffectLists().Load(EFFECT_LIST_STILLBORN_COUNT * 4u), gEffect.capacity);
    for (uint i = 0u; i < stillborn; ++i)
    {
        EffectPushDead(EffectLists().Load((StillbornBaseWord() + i) * 4u));
    }
    EffectLists().Store(EFFECT_LIST_STILLBORN_COUNT * 4u, 0u);
    const uint alive = EffectLists().Load(AliveCountWord(1u - gEffect.parity) * 4u);
    WriteDispatchArgs(EFFECT_ARGS_EVALUATE, alive);
    EffectArgs().Store4(EFFECT_ARGS_DRAW * 4u, uint4(6u, alive, 0u, 0u));
    // Mesh Renderer の indexed draw(使わない枠は indexCount 0 = 何も描かない)。
    const uint counts[EFFECT_MAX_MESH_DRAWS] = { gEffect.meshDrawIndexCount0, gEffect.meshDrawIndexCount1, gEffect.meshDrawIndexCount2, gEffect.meshDrawIndexCount3 };
    for (uint slot = 0u; slot < EFFECT_MAX_MESH_DRAWS; ++slot)
    {
        const uint word = EFFECT_ARGS_MESH_DRAW + slot * EFFECT_ARGS_MESH_DRAW_STRIDE;
        EffectArgs().Store4(word * 4u, uint4(counts[slot], counts[slot] != 0u ? alive : 0u, 0u, 0u));
        EffectArgs().Store(word * 4u + 16u, 0u);
    }
}
