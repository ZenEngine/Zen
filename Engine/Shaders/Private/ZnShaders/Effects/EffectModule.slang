// エフェクトモジュールの取り決め(Docs/Design/EffectSystem.md §2)。モジュールを書く人が読むのはこのファイルだけ。
//
// モジュール = 1 ファイル 1 struct。次の 3 種類のどれか 1 つのインターフェースを実装する:
//   IInitModule     … init(inout <名前>_View p, InitContext ctx)          誕生時に 1 回。出生情報と初期状態を作る
//   IUpdateModule   … update(inout <名前>_View p, UpdateContext ctx)      毎フレーム。保存する状態を更新する
//   IEvaluateModule … evaluate(inout <名前>_View p, EvaluateContext ctx)  毎フレーム。表示値を作る(純関数)
//
// 見出し(cook が同じ文法をテキストとして読む。1 行 1 属性):
//   [EffectModule("Zen.Gravity")]                     安定 id(スタックが参照する。変えるとスタックから外れる)
//   [Menu("Forces/Gravity")]                          追加メニューの位置(省略可。省略時は id)
//   [Reads("Velocity, Age")]                          読むだけの属性(View では読み取り専用の property になる)
//   [Writes("Velocity")]                              書く属性(読みも許す)
//   [ParticleAttribute("Heat", "float")]              独自属性の宣言(型: float/float2/float3/float4/uint)
//   [Param] float3 acceleration = float3(0, -9.8, 0); スタックの行で値を編集できるパラメータ(型は下記)
//
// イベント: [Param] EffectChannel ch; を置き、Init / Update で ctx.emit(ch, e)(下の Channel の節)。
//
// View(<名前>_View)は cook が生成する: 宣言した属性だけを持ち、宣言していない属性に触るとコンパイルエラーになる。
// Evaluate の View は表示用のコピーで、書いた値は次フレームの Update に戻らない。
//
// 禁止(cook が検査する。EffectSystem.md §2-4):
//   - グローバルなシェーダ引数・リソースの宣言(ZFX0001)。参照できるのは p / ctx / [Param] と、このファイルの公開 API だけ。
//   - 書き込み可能な資源・ディスクリプタヒープ・groupshared・アトミック・バリア・前処理指令・予約名(zfx* / __*)(ZFX0002)。
//   - このファイル以外の Effect 内部(骨格 EffectSimulation など)への参照。import できるのは ZnShaders.Core.* だけ(ZFX0003)。
//     cook はモジュールを「このファイルと ZnShaders.Core だけが見える」翻訳単位で別にコンパイルして確かめる。
//   このファイルの zfx で始まるメンバはランタイムが詰める内部用(モジュールからは名前を書けない)。
// 規約(検査しない): 無限ループ・NaN を作らない。
//
// 単位はメートル・秒。+Y が上。
module "ZnShaders.Effects.EffectModule";

__exported import ZnShaders.Core.Math;
import ZnShaders.Core.View;

// ---------------------------------------------------------------------------------------------
// 見出しの属性(Slang に受理させるための宣言。意味づけは cook 側)
// ---------------------------------------------------------------------------------------------

[__AttributeUsage(_AttributeTargets.Struct)]
public struct EffectModuleAttribute { public string id; };

[__AttributeUsage(_AttributeTargets.Struct)]
public struct MenuAttribute { public string path; };

[__AttributeUsage(_AttributeTargets.Struct)]
public struct ReadsAttribute { public string names; };

[__AttributeUsage(_AttributeTargets.Struct)]
public struct WritesAttribute { public string names; };

[__AttributeUsage(_AttributeTargets.Struct)]
public struct ParticleAttributeAttribute { public string name; public string type; };

[__AttributeUsage(_AttributeTargets.Var)]
public struct ParamAttribute {};

// [Param] に並べる表示の印(値・生成コードは変わらない。エディタの部品だけが変わる)。
// [LinearColor] = リニア色(エンジンの LinearColor と同じ意味。1 を超えてよい)。色見本 + 強さ(値 = 色 × 強さ)で編集する。
// float3 / float4 だけ。
[__AttributeUsage(_AttributeTargets.Var)]
public struct LinearColorAttribute {};

// ---------------------------------------------------------------------------------------------
// 乱数(再現可能: 粒の UniqueId・Effect の seed・モジュールインスタンスの salt・stream から決まる)
// ---------------------------------------------------------------------------------------------

// 32bit 整数ハッシュ(PCG 系の出力置換)。
public uint EffectHash(uint x)
{
    uint state = x * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

public uint EffectHashCombine(uint a, uint b)
{
    return EffectHash(a ^ (EffectHash(b) + 0x9E3779B9u + (a << 6u) + (a >> 2u)));
}

// 上位 24bit から [0,1)。
public float EffectUnitFloat(uint h)
{
    return float(h >> 8u) * (1.0 / 16777216.0);
}

// 乱数の鍵。stream を変えると独立な列になる。ctx が持ち、モジュールは ctx.random(stream) で引く。
public struct EffectRandom
{
    public uint key;

    public float next(uint stream)
    {
        return EffectUnitFloat(EffectHashCombine(key, stream));
    }

    public float2 next2(uint stream)
    {
        return float2(next(stream * 2u), next(stream * 2u + 1u));
    }

    public float3 next3(uint stream)
    {
        return float3(next(stream * 3u), next(stream * 3u + 1u), next(stream * 3u + 2u));
    }

    // 単位球面上の一様な方向。
    public float3 unitVector(uint stream)
    {
        const float2 u = next2(stream);
        const float z = 1.0 - 2.0 * u.x;
        const float r = sqrt(max(0.0, 1.0 - z * z));
        const float phi = TWO_PI * u.y;
        return float3(r * cos(phi), z, r * sin(phi));
    }

    // 単位球の内部で一様な点。
    public float3 insideUnitSphere(uint stream)
    {
        return unitVector(stream) * pow(next(stream + 0x51u), 1.0 / 3.0);
    }
};

// 軸 axis(正規化済み)のまわりの半頂角 angleDegrees の円錐の中で一様な方向。u は [0,1)² の乱数。
public float3 EffectSampleCone(float2 u, float3 axis, float angleDegrees)
{
    const float cosMax = cos(radians(clamp(angleDegrees, 0.0, 180.0)));
    const float cosTheta = lerp(1.0, cosMax, u.x);
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const float phi = TWO_PI * u.y;
    const float3 helper = abs(axis.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 t = normalize(cross(helper, axis));
    const float3 b = cross(axis, t);
    return axis * cosTheta + (t * cos(phi) + b * sin(phi)) * sinTheta;
}

// ---------------------------------------------------------------------------------------------
// ランプ(0..1 → 値)。cook がカーブを EFFECT_RAMP_SAMPLES 点に標本化してパラメータ領域へ置く。
// ---------------------------------------------------------------------------------------------

public static const uint EFFECT_RAMP_SAMPLES = 32;

public struct FloatRamp
{
    public uint zfxBuffer; // bindless SRV index(パラメータ領域。ランタイムが詰める)
    public uint zfxOffset; // 標本列の先頭

    public float eval(float t)
    {
        ByteAddressBuffer b = (DescriptorHandle<ByteAddressBuffer>)zfxBuffer;
        const float x = saturate(t) * float(EFFECT_RAMP_SAMPLES - 1);
        const uint i0 = min(uint(x), EFFECT_RAMP_SAMPLES - 2);
        const float f = x - float(i0);
        const float v0 = asfloat(b.Load(zfxOffset + i0 * 4u));
        const float v1 = asfloat(b.Load(zfxOffset + (i0 + 1u) * 4u));
        return lerp(v0, v1, f);
    }
};

public struct ColorRamp
{
    public uint zfxBuffer;
    public uint zfxOffset;

    public float4 eval(float t)
    {
        ByteAddressBuffer b = (DescriptorHandle<ByteAddressBuffer>)zfxBuffer;
        const float x = saturate(t) * float(EFFECT_RAMP_SAMPLES - 1);
        const uint i0 = min(uint(x), EFFECT_RAMP_SAMPLES - 2);
        const float f = x - float(i0);
        const float4 v0 = asfloat(b.Load4(zfxOffset + i0 * 16u));
        const float4 v1 = asfloat(b.Load4(zfxOffset + (i0 + 1u) * 16u));
        return lerp(v0, v1, f);
    }
};

// ---------------------------------------------------------------------------------------------
// シーンの参照(Update から深度衝突などに使う。値はランタイムが入れる)
// ---------------------------------------------------------------------------------------------

/**
* 深度の隣接画素(pixel + step、空なら pixel - step)から面に沿う差分ベクトルを作る(+step 向きにそろえる)。
* 隣が空(深度 0 = 無限遠)のまま逆射影すると w = 0 で割る = シルエットの縁で法線が壊れる / NaN。両側とも空なら false。
*/
bool EffectDepthNeighborDelta(Texture2D<float> depthTex, int2 pixel, int2 step, int2 size, float2 uv0, float2 texel,
    float4x4 invViewProj, float3 surfacePos, out float3 delta)
{
    delta = float3(0.0, 0.0, 0.0);
    const int2 forward = pixel + step;
    if (all(forward < size))
    {
        const float d = depthTex.Load(int3(forward, 0));
        if (d > 0.0)
        {
            delta = WorldPositionFromUv(invViewProj, uv0 + float2(step) * texel, d) - surfacePos;
            return true;
        }
    }
    const int2 backward = pixel - step;
    if (all(backward >= int2(0, 0)))
    {
        const float d = depthTex.Load(int3(backward, 0));
        if (d > 0.0)
        {
            delta = surfacePos - WorldPositionFromUv(invViewProj, uv0 - float2(step) * texel, d);
            return true;
        }
    }
    return false;
}

public struct EffectSceneView
{
    public float4x4 viewProj;
    public float4x4 invViewProj;
    public uint zfxDepthTexture; // bindless SRV index(reverse-Z デバイス深度)。0xFFFFFFFF = 無し。ランタイムが詰める
    public uint depthWidth;
    public uint depthHeight;

    public bool hasDepth()
    {
        return zfxDepthTexture != 0xFFFFFFFFu && depthWidth > 0u && depthHeight > 0u;
    }

    // ワールド位置 pos が、画面に見えている不透明面の奥 thickness メートル以内に入っていれば true。
    // surfacePos = その画素の面の位置、normal = 深度の近傍差分から作った面の法線(カメラ側を向く)。
    // 画面外・カメラ背後・深度なしは false(見えていない面とは衝突しない)。
    public bool collideDepth(float3 pos, float thickness, out float3 surfacePos, out float3 normal)
    {
        surfacePos = pos;
        normal = float3(0.0, 1.0, 0.0);
        if (!hasDepth())
        {
            return false;
        }
        bool valid;
        const float2 uv = UvFromWorldPosition(viewProj, pos, valid);
        if (!valid || any(uv < 0.0) || any(uv > 1.0))
        {
            return false;
        }
        Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)zfxDepthTexture;
        const int2 size = int2(depthWidth, depthHeight);
        const int2 pixel = clamp(int2(uv * float2(size)), int2(0, 0), size - 2);
        const float d = depthTex.Load(int3(pixel, 0));
        if (d <= 0.0)
        {
            return false; // 空(遠平面)
        }
        const float2 texel = 1.0 / float2(size);
        const float2 uv0 = (float2(pixel) + 0.5) * texel;
        surfacePos = WorldPositionFromUv(invViewProj, uv0, d);

        // 粒の奥行き(clip w)と面の奥行きを比べる。
        const float particleW = mul(viewProj, float4(pos, 1.0)).w;
        const float surfaceW = mul(viewProj, float4(surfacePos, 1.0)).w;
        if (particleW < surfaceW || particleW > surfaceW + thickness)
        {
            return false;
        }
        // カメラ向き = 画素の視線を近平面(深度 1)と面より奥(深度 d/2)の 2 点で作る(面が近平面上でもゼロにならない)。
        const float3 toCamera = WorldPositionFromUv(invViewProj, uv0, 1.0) - WorldPositionFromUv(invViewProj, uv0, d * 0.5);
        float3 deltaX;
        float3 deltaY;
        const bool hasX = EffectDepthNeighborDelta(depthTex, pixel, int2(1, 0), size, uv0, texel, invViewProj, surfacePos, deltaX);
        const bool hasY = EffectDepthNeighborDelta(depthTex, pixel, int2(0, 1), size, uv0, texel, invViewProj, surfacePos, deltaY);
        float3 n = cross(deltaY, deltaX);
        const float len = length(n);
        // 隣が両側とも空(1 画素の細い面)で差分が作れないときはカメラ側を向く面とみなす。
        n = (hasX && hasY && len > 1e-8) ? n / len : normalize(toCamera);
        normal = dot(n, toCamera) < 0.0 ? -n : n;
        return true;
    }
};

// ---------------------------------------------------------------------------------------------
// Channel(イベント。EffectSystem.md §4)
//   - 書く: Init / Update の ctx.emit(channel, e)。channel は [Param] EffectChannel をスタックで Channel 名に結び付ける。
//   - 読む: Spawn 欄の FromChannel。生まれた粒の Init では ctx.fromEvent / ctx.sourceEvent が使える。
//   - 次フレーム配信(書いたフレームには読めない)・読み手は全件参照・容量固定(超えた分は捨てて数える)。
//   - 世代はランタイムが付ける: FromChannel で生まれた粒が出すイベントは 1 世代深くなり、上限を超えると捨てて数える。
//   - v0 の payload は固定の EffectEvent(位置・速度・法線・色・値)。任意の型は Effect をまたぐ Channel(E3)で。
// ---------------------------------------------------------------------------------------------

public static const uint EFFECT_CHANNEL_NONE = 0xFFFFFFFFu;
public static const uint EFFECT_CHANNEL_HEADER_BYTES = 16; // count, overflow, droppedByGeneration, pad
public static const uint EFFECT_EVENT_BYTES = 64;

public struct EffectEvent
{
    public float3 position;
    public float3 velocity;
    public float3 normal;
    public float4 color;
    public float value;
};

// スタックで Channel 名に結び付けるパラメータ型(番号 = Effect の Channel 番号。未設定 = 何もしない)。
public struct EffectChannel
{
    public uint zfxIndex; // ランタイムが詰める

    public bool isValid() { return zfxIndex != EFFECT_CHANNEL_NONE; }
};

// ---- ここから下の zfx* はランタイム(骨格)専用。モジュールからは名前を書けない(ZFX0002) ----

// Channel c の領域(parity 0/1 = 二重バッファ)の先頭バイト。
public uint zfxChannelRegion(uint channel, uint parity, uint capacity)
{
    return (channel * 2u + parity) * (EFFECT_CHANNEL_HEADER_BYTES + capacity * EFFECT_EVENT_BYTES);
}

public EffectEvent zfxLoadEvent(RWByteAddressBuffer b, uint record, out uint generation)
{
    EffectEvent e;
    e.position = asfloat(b.Load3(record));
    generation = b.Load(record + 12u);
    e.velocity = asfloat(b.Load3(record + 16u));
    e.value = asfloat(b.Load(record + 28u));
    e.normal = asfloat(b.Load3(record + 32u));
    e.color = asfloat(b.Load4(record + 48u));
    return e;
}

// 骨格が ctx に詰める書き口(モジュールは ctx.emit だけを使う)。
public struct zfxChannelWriter
{
    public uint buffer;        // bindless UAV index(無ければ EFFECT_CHANNEL_NONE)
    public uint count;         // Channel の数(範囲外の番号には書かない)
    public uint capacity;
    public uint writeParity;
    public uint generation;    // この粒の世代(書くイベントは +1)
    public uint maxGeneration;

    public void emit(EffectChannel channel, EffectEvent e)
    {
        if (!channel.isValid() || channel.zfxIndex >= count || buffer == EFFECT_CHANNEL_NONE)
        {
            return;
        }
        RWByteAddressBuffer b = (DescriptorHandle<RWByteAddressBuffer>)buffer;
        const uint region = zfxChannelRegion(channel.zfxIndex, writeParity, capacity);
        const uint eventGeneration = generation + 1u;
        if (eventGeneration > maxGeneration)
        {
            b.InterlockedAdd(region + 8u, 1u); // 連鎖の深さの上限で打ち切り
            return;
        }
        uint slot;
        b.InterlockedAdd(region, 1u, slot);
        if (slot >= capacity)
        {
            b.InterlockedAdd(region + 4u, 1u); // 容量超過
            return;
        }
        const uint record = region + EFFECT_CHANNEL_HEADER_BYTES + slot * EFFECT_EVENT_BYTES;
        b.Store3(record, asuint(e.position));
        b.Store(record + 12u, eventGeneration);
        b.Store3(record + 16u, asuint(e.velocity));
        b.Store(record + 28u, asuint(e.value));
        b.Store3(record + 32u, asuint(e.normal));
        b.Store4(record + 48u, asuint(e.color));
    }
};

// ---------------------------------------------------------------------------------------------
// 段階別の Context(値渡し。外部への書き込みは Init / Update の emit だけ。Evaluate の ctx は書き込み機能を持たない)
// ---------------------------------------------------------------------------------------------

public struct InitContext
{
    public float time;            // この粒の誕生時刻(Effect 時刻・秒。フレーム内の位置を反映)
    public float deltaTime;
    public float spawnFraction;   // フレーム内の誕生位置(0 = 前フレーム末、1 = 今フレーム末)
    public uint uniqueId;
    public uint spawnIndex;       // このフレームに生まれた粒の中での番号
    public uint spawnCount;
    public float4x4 localToWorld; // 誕生時刻での Effect の変換(前フレームとの間を補間済み)
    public float3 emitterVelocity; // Effect 原点のワールド速度(m/s)
    public EffectRandom rng;
    public bool fromEvent;         // FromChannel で生まれた粒か
    public EffectEvent sourceEvent; // fromEvent のとき、生まれるきっかけのイベント
    public zfxChannelWriter zfxChannels;

    public void emit(EffectChannel channel, EffectEvent e) { zfxChannels.emit(channel, e); }

    public float random(uint stream) { return rng.next(stream); }
    public float2 random2(uint stream) { return rng.next2(stream); }
    public float3 random3(uint stream) { return rng.next3(stream); }
    public float3 randomUnitVector(uint stream) { return rng.unitVector(stream); }
    public float3 randomInsideUnitSphere(uint stream) { return rng.insideUnitSphere(stream); }

    // Effect ローカル → ワールド。
    public float3 transformPosition(float3 local) { return mul(localToWorld, float4(local, 1.0)).xyz; }
    public float3 transformDirection(float3 local) { return mul(localToWorld, float4(local, 0.0)).xyz; }
};

public struct UpdateContext
{
    public float time;
    public float deltaTime;
    public uint frameIndex;
    public float4x4 localToWorld;
    public EffectRandom rng;      // フレームごとに変わる(同じフレーム・同じ粒・同じ stream なら同じ値)
    public EffectSceneView scene;
    public zfxChannelWriter zfxChannels;

    public void emit(EffectChannel channel, EffectEvent e) { zfxChannels.emit(channel, e); }

    public float random(uint stream) { return rng.next(stream); }
    public float2 random2(uint stream) { return rng.next2(stream); }
    public float3 random3(uint stream) { return rng.next3(stream); }
    public float3 randomUnitVector(uint stream) { return rng.unitVector(stream); }
};

public struct EvaluateContext
{
    public float time;
    public float4x4 localToWorld;
    public EffectRandom rng;      // 粒ごとに固定(フレームで変わらない)。Evaluate は同じ入力なら同じ結果を返す

    public float random(uint stream) { return rng.next(stream); }
    public float2 random2(uint stream) { return rng.next2(stream); }
    public float3 random3(uint stream) { return rng.next3(stream); }
};

// ---------------------------------------------------------------------------------------------
// インターフェース(印。関数の形は上の説明どおり。View 型がモジュールごとに違うので要件には書かない)
// ---------------------------------------------------------------------------------------------

public interface IInitModule {};
public interface IUpdateModule {};
public interface IEvaluateModule {};
