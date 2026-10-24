// エフェクト骨格の固定カーネル(Docs/Design/EffectSystem.md §3-1)。モジュールに依存しないので全 Effect 共通で、
// エンジンのシェーダビルドで焼く(Part ごとの Update / Init / Evaluate は cook が生成する)。
// C++ 側は生成ミラー(EffectSimulation.CsEffectSpawn.g.h の gEffectCB)で Pass 定数を詰める。
import ZnShaders.Effects.EffectModule;
import ZnShaders.Effects.EffectSimulation;

// エントリの属性は [numthreads] → [shader] の順(シェーダビルドの自動検出が [shader] 直後の関数を拾う)。

// 初期化(capacity スレッド)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsEffectReset(uint3 id : SV_DispatchThreadID)
{
    EffectResetMain(id.x);
}

// 個数計算と Update / Init の引数(1 スレッド)。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsEffectSpawn()
{
    EffectSpawnMain();
}

// Evaluate / Draw の引数(1 スレッド)。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsEffectFinalize()
{
    EffectFinalizeMain();
}

// 粒の奥行きソート(Part に奥行きソートの Renderer があるときだけ)。鍵 → ブロック内 → 大域の段 …
[numthreads(256, 1, 1)]
[shader("compute")]
void CsEffectSortKeys(uint3 id : SV_DispatchThreadID)
{
    EffectSortKeysMain(id.x);
}

[numthreads(1024, 1, 1)]
[shader("compute")]
void CsEffectSortLocal(uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    EffectSortLocalMain(thread.x, group.x);
}

[numthreads(256, 1, 1)]
[shader("compute")]
void CsEffectSortGlobal(uint3 id : SV_DispatchThreadID)
{
    EffectSortGlobalMain(id.x);
}

// Ribbon Renderer の並べ替え(1 グループ。Part に Ribbon があるときだけ)。
[numthreads(1024, 1, 1)]
[shader("compute")]
void CsEffectRibbonSort(uint3 id : SV_GroupThreadID)
{
    EffectRibbonSortMain(id.x);
}

// Channel の書く側を空にする(Channel ごとに 1 スレッド。Part のパスより前に Effect ごとに 1 回)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsEffectChannelBegin(uint3 id : SV_DispatchThreadID)
{
    EffectChannelBeginMain(id.x);
}
