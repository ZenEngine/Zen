// **地形 侵食ベイク CS 群**(ProceduralLandscape.md §3.1 Procedural 層 / §9 L7。CPU 参照 = ZnTerrainCook/Erosion.h)。
// LOD0 の全体高さ場(1 枚の R32F。W×H = sectorsX·256+1 × sectorsZ·256+1。C++ TerrainErosionBake が
// セクタ連結の物理高さから共有境界を畳んで組み立てる)に対して、
//   (a) CsTerrainErosionDroplets: 液滴(水力)。1 スレッド = 1 **排他箱**。箱は一辺 boxSize = 2·reach + jitter の格子で、
//       箱内の液滴は中央 jitter² の領域から出発する。液滴は 1 ステップ最大 1 セル進み、ブラシ半径 + バイリニア隣接を
//       足しても reach を超えないので、**書き込み範囲が箱の中に閉じる** = 別スレッドと同じテクセルに触れない。
//       そのため場へ直接 in-place で書き、箱内の液滴は逐次(自分と前の液滴の削りを次のステップで見る)=
//       液滴 1 個の演算は CPU 参照の SimulateDroplet と同じ式・同じ順序。違いは開始位置の選び方と液滴の順序だけ
//       (バッチごとに格子のオフセットをハッシュでずらす = 出発点の分布は一様)。
//       並列の加算(アトミック加算)に頼らない = 質量保存は CPU と同じく float の丸めだけ。
//   (b) CsTerrainErosionThermal: 熱侵食(安息角)1 反復。gather 形式(自分の流出 + 8 近傍からの流入を
//       近傍の流出計算を再現して集める)= ダブルバッファで順序非依存。式は CPU ThermalPass と同じ。
//   (c) CsTerrainErosionToDelta: (後 − 前) / heightUnit を「±0.5 して 0 方向へ切り捨て」で int16 に
//       (ErosionToLayerDelta と同じ丸め)。R16_SINT W×H。C++ がセクタ 257² に切り出して読み戻す。
// 穴(≥ 3e38)は動かさない・液滴は穴/場外へ踏み込むと死に、運んでいる土砂を最後の有効位置へ置く。
import ZnShaders.Core.Math;

struct TerrainErosionConstants
{
    uint fieldSrv;      // Texture2D<float> R32F W×H(Thermal/ToDelta の入力)
    uint fieldUav;      // RWTexture2D<float> R32F(Droplets: in-place / Thermal: 出力側)
    uint beforeSrv;     // ToDelta: 開始時の場(R32F)
    uint deltaUav;      // ToDelta: RWTexture2D<int> R16_SINT

    uint width;
    uint height;
    float spacing;      // サンプル間隔 m
    uint seed;

    uint dropletBase;   // このバッチの先頭液滴 index(箱 t の k 番目 = dropletBase + t·dropletsPerBox + k)
    uint maxLifetime;
    uint erosionRadius;
    uint dropletsPerBox; // 出発領域が場に完全に入る箱の液滴数(欠けた箱は面積比で減らす)

    int boxOriginX;     // 箱 (0,0) の左上(テクセル。負になりうる)
    int boxOriginZ;
    uint boxesX;
    uint boxesZ;

    uint boxSize;       // 2·reach + jitter
    uint reach;         // maxLifetime + ブラシ半径 + 2
    uint jitter;        // 出発領域の一辺
    uint _pad0;

    float inertia;
    float sedimentCapacityFactor;
    float minSedimentCapacity;
    float depositSpeed;

    float erodeSpeed;
    float evaporateSpeed;
    float gravity;
    float initialWater;

    float initialSpeed;
    float thermalTalusTan;
    float thermalRate;
    float heightUnit;   // ToDelta: int16 1 単位 = m
};
ConstantBuffer<TerrainErosionConstants> gErosion : register(b2);

static const float kHoleHeight = 3.0e38;
static const int kMaxBrushRadius = 8; // C++ TerrainErosionBake::kMaxBrushRadius と同値

// ---- 共通 ----

// 整数ハッシュ(Erosion.cpp ErosionHash と同式)。
uint ErosionHash(uint seed, uint index, uint salt)
{
    uint h = seed * 0x9E3779B1u;
    h ^= index * 0x85EBCA77u;
    h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
    h ^= salt * 0x27D4EB2Fu;
    h = (h ^ (h >> 13)) * 0x165667B1u;
    h ^= h >> 16;
    return h;
}

float HashUnit(uint h)
{
    return float(h >> 8) * (1.0 / 16777216.0); // [0,1)
}

bool IsHole(float h) { return h >= kHoleHeight; }

bool InField(int x, int z)
{
    return x >= 0 && z >= 0 && x < int(gErosion.width) && z < int(gErosion.height);
}

float LoadField(Texture2D<float> field, int x, int z)
{
    return field.Load(int3(x, z, 0));
}

// ---- (a) 液滴(箱内 in-place。式は Erosion.cpp SimulateDroplet と同じ)----

float ReadRw(RWTexture2D<float> field, int x, int z)
{
    return field[uint2(uint(x), uint(z))];
}

// 4 隅が全て有効(範囲内・穴でない)か。cx,cz = セル左上。
bool CellValidRw(RWTexture2D<float> field, int cx, int cz)
{
    if (cx < 0 || cz < 0 || cx >= int(gErosion.width) - 1 || cz >= int(gErosion.height) - 1)
    {
        return false;
    }
    return !IsHole(ReadRw(field, cx, cz)) && !IsHole(ReadRw(field, cx + 1, cz))
        && !IsHole(ReadRw(field, cx, cz + 1)) && !IsHole(ReadRw(field, cx + 1, cz + 1));
}

// バイリニア高さと勾配(セル単位)。
void SampleHeightGradientRw(RWTexture2D<float> field, float px, float pz, out float outH, out float outGx, out float outGz)
{
    const int cx = int(floor(px));
    const int cz = int(floor(pz));
    const float u = px - float(cx);
    const float v = pz - float(cz);
    const float h00 = ReadRw(field, cx, cz), h10 = ReadRw(field, cx + 1, cz);
    const float h01 = ReadRw(field, cx, cz + 1), h11 = ReadRw(field, cx + 1, cz + 1);
    outGx = (h10 - h00) * (1.0 - v) + (h11 - h01) * v;
    outGz = (h01 - h00) * (1.0 - u) + (h11 - h10) * u;
    const float top = h00 + (h10 - h00) * u;
    const float bottom = h01 + (h11 - h01) * u;
    outH = top + (bottom - top) * v;
}

// 位置の 4 隅へバイリニア重みで amount を足す(呼び手が CellValid 済み)。
void DepositAt(RWTexture2D<float> field, float px, float pz, float amount)
{
    const int cx = int(floor(px));
    const int cz = int(floor(pz));
    const float u = px - float(cx);
    const float v = pz - float(cz);
    const uint2 c00 = uint2(uint(cx), uint(cz));
    field[c00] = field[c00] + amount * (1.0 - u) * (1.0 - v);
    field[c00 + uint2(1, 0)] = field[c00 + uint2(1, 0)] + amount * u * (1.0 - v);
    field[c00 + uint2(0, 1)] = field[c00 + uint2(0, 1)] + amount * (1.0 - u) * v;
    field[c00 + uint2(1, 1)] = field[c00 + uint2(1, 1)] + amount * u * v;
}

// ブラシ(半径 r の円錐重み。z 外側 x 内側 = CPU BuildBrush の並び)で amount を削る。穴/範囲外を除いた重みで正規化。
void ErodeAt(RWTexture2D<float> field, float px, float pz, float amount)
{
    const int cx = int(floor(px));
    const int cz = int(floor(pz));
    const int r = clamp(int(gErosion.erosionRadius), 1, kMaxBrushRadius);
    const float fr = float(r);
    float sum = 0.0;
    for (int dz = -r; dz <= r; ++dz)
    {
        for (int dx = -r; dx <= r; ++dx)
        {
            const float w = fr - sqrt(float(dx * dx + dz * dz));
            if (w <= 0.0) continue;
            const int x = cx + dx, z = cz + dz;
            if (!InField(x, z) || IsHole(ReadRw(field, x, z))) continue;
            sum = sum + w;
        }
    }
    if (sum <= 0.0) return;
    const float scale = amount / sum;
    for (int dz = -r; dz <= r; ++dz)
    {
        for (int dx = -r; dx <= r; ++dx)
        {
            const float w = fr - sqrt(float(dx * dx + dz * dz));
            if (w <= 0.0) continue;
            const int x = cx + dx, z = cz + dz;
            if (!InField(x, z)) continue;
            const uint2 c = uint2(uint(x), uint(z));
            const float cell = field[c];
            if (IsHole(cell)) continue;
            field[c] = cell - w * scale;
        }
    }
}

void SimulateDroplet(RWTexture2D<float> field, float startX, float startZ, uint index)
{
    float px = startX;
    float pz = startZ;
    float dx = 0.0, dz = 0.0;
    float speed = gErosion.initialSpeed;
    float water = gErosion.initialWater;
    float sediment = 0.0;
    const float invSpacing = gErosion.spacing > 0.0 ? 1.0 / gErosion.spacing : 1.0;
    if (!CellValidRw(field, int(floor(px)), int(floor(pz))))
    {
        return;
    }
    for (uint life = 0; life < gErosion.maxLifetime; ++life)
    {
        float h0, gx, gz;
        SampleHeightGradientRw(field, px, pz, h0, gx, gz);
        dx = dx * gErosion.inertia - gx * (1.0 - gErosion.inertia);
        dz = dz * gErosion.inertia - gz * (1.0 - gErosion.inertia);
        const float len = sqrt(dx * dx + dz * dz);
        if (len > 0.0)
        {
            dx = dx / len;
            dz = dz / len;
        }
        else
        {
            const float a = HashUnit(ErosionHash(gErosion.seed, index, 16 + life)) * TWO_PI;
            dx = cos(a);
            dz = sin(a);
        }
        const float nx = px + dx;
        const float nz = pz + dz;
        if (!CellValidRw(field, int(floor(nx)), int(floor(nz))))
        {
            DepositAt(field, px, pz, sediment); // 場外/穴 = 最後の有効位置へ置いて終了
            return;
        }
        float h1, ngx, ngz;
        SampleHeightGradientRw(field, nx, nz, h1, ngx, ngz);
        const float dh = h1 - h0;
        const float capacity = max(-dh * invSpacing, gErosion.minSedimentCapacity) * speed * water * gErosion.sedimentCapacityFactor;
        if (sediment > capacity || dh > 0.0)
        {
            const float amount = dh > 0.0 ? min(dh, sediment) : (sediment - capacity) * gErosion.depositSpeed;
            sediment = sediment - amount;
            DepositAt(field, px, pz, amount);
        }
        else
        {
            const float amount = min((capacity - sediment) * gErosion.erodeSpeed, -dh);
            sediment = sediment + amount;
            ErodeAt(field, px, pz, amount);
        }
        speed = sqrt(max(speed * speed - dh * gErosion.gravity, 0.0));
        water = water * (1.0 - gErosion.evaporateSpeed);
        px = nx;
        pz = nz;
    }
    DepositAt(field, px, pz, sediment); // 寿命切れ
}

[numthreads(16, 1, 1)]
[shader("compute")]
void CsTerrainErosionDroplets(uint3 dtid : SV_DispatchThreadID)
{
    const uint boxCount = gErosion.boxesX * gErosion.boxesZ;
    if (dtid.x >= boxCount)
    {
        return;
    }
    RWTexture2D<float> field = (DescriptorHandle<RWTexture2D<float>>)gErosion.fieldUav;
    const uint t = dtid.x;
    const int ox = gErosion.boxOriginX + int((t % gErosion.boxesX) * gErosion.boxSize);
    const int oz = gErosion.boxOriginZ + int((t / gErosion.boxesX) * gErosion.boxSize);
    // 出発領域 = 箱中央 jitter² ∩ 場 [0, W−1) × [0, H−1)(整数。C++ PlanErosionBatch と同じ式)。
    const int x0 = max(ox + int(gErosion.reach), 0);
    const int x1 = min(ox + int(gErosion.reach + gErosion.jitter), int(gErosion.width) - 1);
    const int z0 = max(oz + int(gErosion.reach), 0);
    const int z1 = min(oz + int(gErosion.reach + gErosion.jitter), int(gErosion.height) - 1);
    if (x1 <= x0 || z1 <= z0)
    {
        return;
    }
    const uint area = uint(x1 - x0) * uint(z1 - z0);
    const uint full = gErosion.jitter * gErosion.jitter;
    const uint count = (gErosion.dropletsPerBox * area + full / 2) / full;
    for (uint k = 0; k < count; ++k)
    {
        const uint index = gErosion.dropletBase + t * gErosion.dropletsPerBox + k;
        const float sx = float(x0) + HashUnit(ErosionHash(gErosion.seed, index, 1)) * float(x1 - x0);
        const float sz = float(z0) + HashUnit(ErosionHash(gErosion.seed, index, 2)) * float(z1 - z0);
        SimulateDroplet(field, sx, sz, index);
    }
}

// ---- (b) 熱侵食 1 反復(gather)----
static const int kThermalDx[8] = { -1, 0, 1, -1, 1, -1, 0, 1 };
static const int kThermalDz[8] = { -1, -1, -1, 0, 0, 1, 1, 1 };

// セル (x,z)(高さ h・穴でない)の 8 近傍への余剰。sum/maxExcess を返す。CPU ThermalPass と同式。
void ThermalExcess(Texture2D<float> field, int x, int z, float h, out float excess[8], out float sum, out float maxExcess)
{
    const float talusOrtho = gErosion.thermalTalusTan * gErosion.spacing;
    const float talusDiag = talusOrtho * 1.41421356;
    sum = 0.0;
    maxExcess = 0.0;
    [unroll]
    for (uint n = 0; n < 8; ++n)
    {
        excess[n] = 0.0;
        const int nx = x + kThermalDx[n], nz = z + kThermalDz[n];
        if (!InField(nx, nz)) continue;
        const float hn = LoadField(field, nx, nz);
        if (IsHole(hn)) continue;
        const bool diag = kThermalDx[n] != 0 && kThermalDz[n] != 0;
        const float e = (h - hn) - (diag ? talusDiag : talusOrtho);
        if (e > 0.0)
        {
            excess[n] = e;
            sum += e;
            maxExcess = max(maxExcess, e);
        }
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainErosionThermal(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gErosion.width || dtid.y >= gErosion.height)
    {
        return;
    }
    Texture2D<float> src = (DescriptorHandle<Texture2D<float>>)gErosion.fieldSrv;
    RWTexture2D<float> dst = (DescriptorHandle<RWTexture2D<float>>)gErosion.fieldUav;
    const int x = int(dtid.x), z = int(dtid.y);
    const float h = LoadField(src, x, z);
    if (IsHole(h))
    {
        dst[dtid.xy] = h;
        return;
    }
    // 流出(自分の余剰 → 低い近傍へ move を余剰比で配る = 総量 move)。
    float excess[8];
    float sum, maxExcess;
    ThermalExcess(src, x, z, h, excess, sum, maxExcess);
    float delta = 0.0;
    if (sum > 0.0)
    {
        const float move = gErosion.thermalRate * 0.5 * maxExcess;
        [unroll]
        for (uint n = 0; n < 8; ++n)
        {
            if (excess[n] > 0.0) delta -= move * (excess[n] / sum);
        }
    }
    // 流入(各近傍 n の流出計算を再現し、自分向きの分だけ足す)。
    [unroll]
    for (uint n = 0; n < 8; ++n)
    {
        const int nx = x + kThermalDx[n], nz = z + kThermalDz[n];
        if (!InField(nx, nz)) continue;
        const float hn = LoadField(src, nx, nz);
        if (IsHole(hn)) continue;
        float ne[8];
        float nsum, nmax;
        ThermalExcess(src, nx, nz, hn, ne, nsum, nmax);
        if (nsum <= 0.0) continue;
        const uint back = 7 - n; // n の近傍表で「自分」= 逆方向(表が中心対称)
        if (ne[back] > 0.0)
        {
            delta += (gErosion.thermalRate * 0.5 * nmax) * (ne[back] / nsum);
        }
    }
    dst[dtid.xy] = h + delta;
}

// ---- (c) 後 − 前 → int16 差分(ErosionToLayerDelta と同じ丸め)----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainErosionToDelta(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gErosion.width || dtid.y >= gErosion.height)
    {
        return;
    }
    Texture2D<float> before = (DescriptorHandle<Texture2D<float>>)gErosion.beforeSrv;
    Texture2D<float> after = (DescriptorHandle<Texture2D<float>>)gErosion.fieldSrv;
    RWTexture2D<int> delta = (DescriptorHandle<RWTexture2D<int>>)gErosion.deltaUav;
    const float b = before.Load(int3(dtid.xy, 0));
    const float a = after.Load(int3(dtid.xy, 0));
    if (IsHole(b) || IsHole(a))
    {
        delta[dtid.xy] = 0;
        return;
    }
    const float invUnit = gErosion.heightUnit > 0.0 ? 1.0 / gErosion.heightUnit : 0.0;
    const float d = (a - b) * invUnit;
    const float rounded = d + (d >= 0.0 ? 0.5 : -0.5);
    const float clamped = clamp(rounded, -32768.0, 32767.0);
    delta[dtid.xy] = int(clamped);
}
