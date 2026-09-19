// **FFT 海洋: スペクトル生成 CS**(Docs/Design/Ocean.md §2)。
//  - CsOceanInitialSpectrum: H0(k) と H0(-k) を RGBA32F(N²)へ書く(設定変更時のみ)。
//    JONSWAP × cos² 方向分布を k 格子の分散スペクトル Ph(k) に変換し、hash 乱数(seed 固定 = 決定的)の
//    ガウス 2 変量で h0 = (ξr + iξi)/√2 · √Ph。k=0 は 0(DC 無し)。kMin/kMax = カスケードの帯域窓
//    (ハード分割 = カスケード間でエネルギーが二重計上されない)。
//  - CsOceanTimeSpectrum: h(k,t) = h0(k)e^{-iωt} + conj(h0(-k))e^{+iωt}(ω = √(g|k|))を時間発展し、
//    (逆 FFT は e^{+ik·x} 合成なので h0(k) の項は位相 k·x − ωt = **+k 方向へ進む**。cos² 方向分布は風下 k にだけ
//    エネルギーを置くので、この符号でないと波が風上へ進む。位相 φ = ωt は per-texel の累積テクスチャ
//    (φ += ω·dt、2π で折返し)で持ち、fp32 の ω·t が長時間で桁落ちしないようにする。)
//    2 実信号 1 複素パッキング(全て Hermitian = IFFT 後の real/imag 直読み)で複素テクスチャへ:
//      z0 = h + i·Dx、z1 = Dz + i·∂Dx/∂z(= ∂Dz/∂x。非回転場なので対称)
//      z2 = ∂h/∂x + i·∂h/∂z、z3 = ∂Dx/∂x + i·∂Dz/∂z
//      z4 = ∂Dx/∂t + i·∂Dz/∂t(velocityUav != 0 のとき。foam 移流用の表面水平速度)
//    微分をスペクトルで取る = 有限差分の sinc 減衰なしの厳密勾配(法線/Jacobian/移流が正確)。
// C++ 側の純関数ミラー = ZnRenderer/OceanSpectrum.h(振幅上限見積とテストが同式を使う)。
import ZnShaders.Core.Math; // PI(正典)

struct OceanSpectrumConstants
{
    uint resolution;      // N(128/256/512)
    uint seed;
    uint h0Uav;           // CsOceanInitialSpectrum: RWTexture2D<float4>(xy = h0(k), zw = h0(-k))
    uint h0Srv;           // CsOceanTimeSpectrum: Texture2D<float4>
    uint spectrum0Uav;    // RWTexture2D<float2>: z0
    uint spectrum1Uav;    // z1
    uint spectrum2Uav;    // z2
    uint spectrum3Uav;    // z3
    uint velocityUav;     // z4(0xFFFFFFFF = 出力しない。0 は有効な bindless index になり得る)
    uint phaseUav;        // CsOceanTimeSpectrum: RWTexture2D<float> 位相 φ の累積(read-modify-write)
    float deltaTime;      // 前フレームからの経過秒(φ += ω·dt)
    uint resetPhase;      // 1 = φ = ω·time で初期化(H0 再生成/テクスチャ再生成/大きな時間ジャンプ)
    float patchLength;    // L(m)
    float windSpeed;      // U10(m/s)
    float windDirX;       // 風向(単位ベクトル。XZ 平面)
    float windDirZ;
    float fetch;          // フェッチ(m)
    float time;           // 秒
    float kMin;           // 帯域窓 [kMin, kMax)
    float kMax;
    float swell;          // うねり 0..1(長波の方向集中 + うねり成分の有義波高 = 1.2m × swell)
    float swellWavelength; // うねり成分のピーク波長(m)
    float swellDirX;      // うねりの進行方向(単位ベクトル。XZ 平面)
    float swellDirZ;
};
ConstantBuffer<OceanSpectrumConstants> gOceanSpectrum : register(b2);

static const float kOceanGravity = 9.81;

// ---- 乱数(決定的 hash → ガウス)。C++ OceanSpectrum.h の OceanHashUint と同式。 ----
uint OceanHashUint(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float OceanHashToUnit(uint h)
{
    return (float(h >> 8) + 0.5) / 16777216.0; // (0,1)
}

// Box-Muller で独立なガウス 2 変量(N(0,1))。
float2 OceanGaussian2(uint2 texel, uint seed)
{
    const uint base = OceanHashUint(texel.x * 0x9E3779B1u ^ OceanHashUint(texel.y * 0x85EBCA77u ^ seed * 0xC2B2AE3Du));
    const float u1 = OceanHashToUnit(OceanHashUint(base ^ 0x1u));
    const float u2 = OceanHashToUnit(OceanHashUint(base ^ 0x2u));
    const float r = sqrt(-2.0 * log(max(u1, 1e-7)));
    const float a = 2.0 * PI * u2;
    return float2(r * cos(a), r * sin(a));
}

// ---- 方向分布(周波数依存。Hasselmann 1980 型 + うねり項。Horvath 2015 "Empirical directional wave spectra") ----
// D(θ,ω) = Q(s) · cos^{2s}((θ-θw)/2)。s はピーク付近で最大(方向が揃う)、高周波ほど広がる(風波の乱れ)。
//   ω ≤ ωp: s = 6.97 (ω/ωp)^{4.06}   /   ω > ωp: s = 9.77 (ω/ωp)^{-2.33 - 1.45 (U ωp/g - 1.17)}
//   うねり: s += 16 tanh(ωp/ω) swell²(長波ほど方向が揃う = 遠くから来たうねりの筋)
// Q(s) = 4^s Γ(s+1)² / (2π Γ(2s+1))(∫D dθ = 1)。lnΓ は Stirling(x ≥ 1 で相対誤差 < 1e-6)。
// C++ ミラー: ZnRenderer/OceanSpectrum.h(OceanDirectionalSpread / OceanLogGamma。同式)。
float OceanLogGamma(float x)
{
    const float inv = 1.0 / x;
    return (x - 0.5) * log(x) - x + 0.91893853 + inv * (1.0 / 12.0 - inv * inv * (1.0 / 360.0));
}

// Q(s) cos^{2s}(θ/2)(正規化済み。cos^{2s}(θ/2) = ((1 + cos θ)/2)^s)。
float OceanCosPowSpread(float cosTheta, float s)
{
    const float halfCos = max(0.5 + 0.5 * cosTheta, 0.0);
    const float lnQ = s * 1.38629436 + 2.0 * OceanLogGamma(s + 1.0) - OceanLogGamma(2.0 * s + 1.0) - 1.83787707;
    return exp(lnQ) * pow(halfCos, s);
}

float OceanDirectionalSpread(float cosTheta, float omega, float omegaPeak, float windSpeed, float swell)
{
    const float ratio = omega / omegaPeak;
    float s = omega <= omegaPeak
        ? 6.97 * pow(ratio, 4.06)
        : 9.77 * pow(ratio, -2.33 - 1.45 * (windSpeed * omegaPeak / kOceanGravity - 1.17));
    s += 16.0 * tanh(1.0 / ratio) * swell * swell;
    s = clamp(s, 0.0, 100.0);
    return OceanCosPowSpread(cosTheta, s);
}

// ---- うねり成分(遠方の嵐から届いた長周期波。風波とは独立のスペクトル)----
// S_s(ω) = (Hs²/16) · N(ω; ωs, σ = 0.08 ωs)(分散 = Hs²/16 の正規分布)、Hs = 1.2m × swell、ωs = √(g·2π/λs)。
// 方向は swellDir 周りの cos^{2s}(s = 30。うねりは方向が揃う)。Ph 変換は風波と同じ。
// C++ ミラー: ZnRenderer/OceanSpectrum.h OceanSwellVariance(同式)。
float OceanSwellVariance(float2 k, float patchLength, float swell, float swellWavelength, float2 swellDir, float kMin, float kMax)
{
    const float kLen = length(k);
    if (kLen < 1e-6 || swell <= 0.0 || swellWavelength <= 1.0 || kLen < kMin || kLen >= kMax)
    {
        return 0.0;
    }
    const float g = kOceanGravity;
    const float omega = sqrt(g * kLen);
    const float omegaSwell = sqrt(g * 2.0 * PI / swellWavelength);
    const float sigma = 0.08 * omegaSwell;
    const float hs = 1.2 * swell;
    const float x = (omega - omegaSwell) / sigma;
    const float s = (hs * hs / 16.0) * exp(-0.5 * x * x) / (sigma * 2.50662827);
    const float cosTheta = dot(k / kLen, swellDir);
    const float d = OceanCosPowSpread(cosTheta, 30.0);
    const float dOmegaDk = g / (2.0 * omega);
    const float deltaK = 2.0 * PI / patchLength;
    return s * d * dOmegaDk / kLen * deltaK * deltaK;
}

// ---- JONSWAP(周波数スペクトル)× 方向分布 → k 格子の分散 Ph(k)(Δk² 込み)。 ----
// S(ω) = α g² / ω⁵ · exp(-1.25 (ωp/ω)⁴) · γ^r、r = exp(-(ω-ωp)²/(2σ²ωp²))、σ = 0.07(ω≤ωp)/0.09。
// α = 0.076 (U²/(F g))^0.22、ωp = 22 (g²/(U F))^{1/3}。
// Ph(k) = S(ω) D(θ,ω) (dω/dk) / |k| · Δk²(dω/dk = g/(2ω))。
float OceanJonswapVariance(float2 k, float patchLength, float windSpeed, float2 windDir, float fetch, float kMin, float kMax,
    float swell)
{
    const float kLen = length(k);
    if (kLen < 1e-6 || windSpeed <= 0.0 || fetch <= 0.0 || kLen < kMin || kLen >= kMax)
    {
        return 0.0;
    }
    const float g = kOceanGravity;
    const float omega = sqrt(g * kLen);
    const float dimensionless = windSpeed * windSpeed / (fetch * g);
    const float alpha = 0.076 * pow(dimensionless, 0.22);
    const float omegaPeak = 22.0 * pow(g * g / (windSpeed * fetch), 1.0 / 3.0);
    const float sigma = omega <= omegaPeak ? 0.07 : 0.09;
    const float r = exp(-(omega - omegaPeak) * (omega - omegaPeak) / (2.0 * sigma * sigma * omegaPeak * omegaPeak));
    const float gamma = 3.3;
    const float s = alpha * g * g / pow(omega, 5.0) * exp(-1.25 * pow(omegaPeak / omega, 4.0)) * pow(gamma, r);
    const float cosTheta = dot(k / kLen, windDir);
    const float d = OceanDirectionalSpread(cosTheta, omega, omegaPeak, windSpeed, swell);
    const float dOmegaDk = g / (2.0 * omega);
    const float deltaK = 2.0 * PI / patchLength;
    return s * d * dOmegaDk / kLen * deltaK * deltaK;
}

// texel index → k(格子中心を k=0 に。n - N/2)。
float2 OceanWaveVector(int2 texel, uint resolution, float patchLength)
{
    const float2 n = float2(texel) - float(resolution) * 0.5;
    return n * (2.0 * PI / patchLength);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanInitialSpectrum(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gOceanSpectrum.resolution;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    const float2 windDir = float2(gOceanSpectrum.windDirX, gOceanSpectrum.windDirZ);
    const int2 texel = int2(dtid.xy);
    const int2 texelNeg = int2((n - dtid.x) % n, (n - dtid.y) % n); // -k(Nyquist 行は自己対)
    const float2 k = OceanWaveVector(texel, n, gOceanSpectrum.patchLength);
    const float2 kNeg = OceanWaveVector(texelNeg, n, gOceanSpectrum.patchLength);
    const float2 swellDir = float2(gOceanSpectrum.swellDirX, gOceanSpectrum.swellDirZ);
    const float ph = OceanJonswapVariance(k, gOceanSpectrum.patchLength, gOceanSpectrum.windSpeed, windDir,
            gOceanSpectrum.fetch, gOceanSpectrum.kMin, gOceanSpectrum.kMax, gOceanSpectrum.swell)
        + OceanSwellVariance(k, gOceanSpectrum.patchLength, gOceanSpectrum.swell, gOceanSpectrum.swellWavelength, swellDir,
            gOceanSpectrum.kMin, gOceanSpectrum.kMax);
    const float phNeg = OceanJonswapVariance(kNeg, gOceanSpectrum.patchLength, gOceanSpectrum.windSpeed, windDir,
            gOceanSpectrum.fetch, gOceanSpectrum.kMin, gOceanSpectrum.kMax, gOceanSpectrum.swell)
        + OceanSwellVariance(kNeg, gOceanSpectrum.patchLength, gOceanSpectrum.swell, gOceanSpectrum.swellWavelength, swellDir,
            gOceanSpectrum.kMin, gOceanSpectrum.kMax);
    const float2 xi = OceanGaussian2(dtid.xy, gOceanSpectrum.seed);
    const float2 xiNeg = OceanGaussian2(uint2(texelNeg), gOceanSpectrum.seed);
    // 振幅係数 1/2(C++ kOceanInitialAmplitudeScale と同値): 時間合成 h0(k)e^{-iφ} + conj(h0(-k))e^{+iφ} の実信号分散は
    // 4c²·ΣPh なので c = 1/2 で分散 = ΣPh = スペクトルの m0(Hs = 4√m0)。旧 1/√2 は分散 2 倍 = Hs √2 倍だった。
    const float2 h0 = xi * (sqrt(ph) * 0.5);
    const float2 h0Neg = xiNeg * (sqrt(phNeg) * 0.5);
    RWTexture2D<float4> dst = (DescriptorHandle<RWTexture2D<float4>>)gOceanSpectrum.h0Uav;
    dst[dtid.xy] = float4(h0, h0Neg);
}

float2 OceanComplexMul(float2 a, float2 b)
{
    return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

// 複素数 c に i を掛ける: i·(a+bi) = -b + ai。
float2 OceanMulI(float2 c)
{
    return float2(-c.y, c.x);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanTimeSpectrum(uint3 dtid : SV_DispatchThreadID)
{
    const uint n = gOceanSpectrum.resolution;
    if (dtid.x >= n || dtid.y >= n)
    {
        return;
    }
    Texture2D<float4> h0Tex = (DescriptorHandle<Texture2D<float4>>)gOceanSpectrum.h0Srv;
    const float4 h0Pair = h0Tex.Load(int3(dtid.xy, 0));
    const float2 k = OceanWaveVector(int2(dtid.xy), n, gOceanSpectrum.patchLength);
    const float kLen = length(k);
    const float omega = sqrt(kOceanGravity * kLen);
    // 位相の累積(per-texel)。reset は絶対時間から、以降は dt の積算 = 有界で精度が落ちない。
    RWTexture2D<float> phaseTex = (DescriptorHandle<RWTexture2D<float>>)gOceanSpectrum.phaseUav;
    const float twoPi = 2.0 * PI;
    float phase = gOceanSpectrum.resetPhase != 0
        ? omega * gOceanSpectrum.time
        : phaseTex[dtid.xy] + omega * gOceanSpectrum.deltaTime;
    phase -= floor(phase / twoPi) * twoPi;
    phaseTex[dtid.xy] = phase;
    const float2 e = float2(cos(phase), sin(phase));
    const float2 eConj = float2(e.x, -e.y);
    const float2 h0 = h0Pair.xy;
    const float2 h0NegConj = float2(h0Pair.z, -h0Pair.w);
    // h = h0 e^{-iφ} + conj(h0(-k)) e^{+iφ}(Hermitian: h(-k) = conj(h(k)))。e^{+ik·x} 合成で +k 方向へ進む。
    const float2 h = OceanComplexMul(h0, eConj) + OceanComplexMul(h0NegConj, e);
    // k 依存の乗数は k=0 と Nyquist 行で 0 に固定(Nyquist の自己共役 bin に虚数乗数を掛けると
    // Hermitian が壊れて実信号でなくなる)。
    float2 kHat = 0.0;
    float2 km = 0.0;
    const bool nyquist = (dtid.x == 0) || (dtid.y == 0);
    if (kLen > 1e-6 && !nyquist)
    {
        kHat = k / kLen;
        km = k;
    }
    // z0 = h + i·Dx、Dx = -i·k̂x·h → i·Dx = k̂x·h。
    const float2 z0 = h * (1.0 + kHat.x);
    // z1 = Dz + i·Dxz。Dz = -i·k̂z·h = k̂z·(h.y, -h.x)。Dxz = ∂Dx/∂z = kz·k̂x·h(実乗数)→ i·Dxz = kz·k̂x·i·h。
    const float2 z1 = kHat.y * float2(h.y, -h.x) + (km.y * kHat.x) * OceanMulI(h);
    // z2 = hx + i·hz。hx = i·kx·h、i·hz = i·(i·kz·h) = -kz·h。
    const float2 z2 = km.x * OceanMulI(h) - km.y * h;
    // z3 = Dxx + i·Dzz。Dxx = ∂Dx/∂x = kx·k̂x·h(実)、i·Dzz = i·(kz·k̂z·h) = kz·k̂z·i·h。
    const float2 z3 = (km.x * kHat.x) * h + (km.y * kHat.y) * OceanMulI(h);
    RWTexture2D<float2> dst0 = (DescriptorHandle<RWTexture2D<float2>>)gOceanSpectrum.spectrum0Uav;
    RWTexture2D<float2> dst1 = (DescriptorHandle<RWTexture2D<float2>>)gOceanSpectrum.spectrum1Uav;
    RWTexture2D<float2> dst2 = (DescriptorHandle<RWTexture2D<float2>>)gOceanSpectrum.spectrum2Uav;
    RWTexture2D<float2> dst3 = (DescriptorHandle<RWTexture2D<float2>>)gOceanSpectrum.spectrum3Uav;
    dst0[dtid.xy] = z0;
    dst1[dtid.xy] = z1;
    dst2[dtid.xy] = z2;
    dst3[dtid.xy] = z3;
    if (gOceanSpectrum.velocityUav != 0xFFFFFFFFu)
    {
        // ḣ = -iω·(h0 e^{-iφ} - conj(h0(-k)) e^{+iφ}) = -iω·hDiff。velX = ∂Dx/∂t = -i·k̂x·ḣ = -ω·k̂x·hDiff。
        // z4 = velX + i·velZ = -ω·(k̂x·hDiff + k̂z·i·hDiff)(hDiff は反 Hermitian → z4 は Hermitian)。
        const float2 hDiff = OceanComplexMul(h0, eConj) - OceanComplexMul(h0NegConj, e);
        const float2 z4 = -omega * (kHat.x * hDiff + kHat.y * OceanMulI(hDiff));
        RWTexture2D<float2> dst4 = (DescriptorHandle<RWTexture2D<float2>>)gOceanSpectrum.velocityUav;
        dst4[dtid.xy] = z4;
    }
}
