// Work Graph(SM 6.8)の最小例: 再帰ノードで K 分木を 1 本たどる。
// Slang(2026.5.2)にはノードシェーダの組み込みが無いので、このファイルだけ HLSL を dxc で lib_6_8 にコンパイルする
// (CompileShaders.ps1 の dxc 節。Generated/WorkGraphShaders.h へ埋め込む)。
//
// 木は暗黙配置(ノード i の子 = i*K + 1 + j、根 = 0)。ノードごとに float4 を 1 つ読み、w が閾値以上なら「見える」として
// 子へ再帰する。葉と訪問数はアドレスを散らした原子加算で数える(1 本のアドレスへ全部足すと原子の競合を測ってしまう)。
// 根の記録は CPU から 1 本だけ入れる(DispatchGraph の NodeCPUInput)。

struct Params
{
	uint fanout;        // K(<= kMaxFanout)
	uint leafDepth;     // 葉の深さ(根 = 0)
	float threshold;    // この値以上の w を「見える」とする
	uint nodeCount;     // 平坦版が走査するノード数
};

static const uint kMaxFanout = 8;
static const uint kCounterSpread = 1024; // 原子加算を散らすアドレス数(葉 = [0, 1024)、訪問 = [1024, 2048))

ConstantBuffer<Params> g_params : register(b0);
StructuredBuffer<float4> g_nodes : register(t0);
RWStructuredBuffer<uint> g_counters : register(u0);

struct NodeRecord
{
	uint node;
	uint depth;
};

void CountLeaf(uint node)
{
	InterlockedAdd(g_counters[node % kCounterSpread], 1);
}

void CountVisit(uint node)
{
	InterlockedAdd(g_counters[kCounterSpread + (node % kCounterSpread)], 1);
}

// 変種 A: thread launch。1 記録 = 1 ノード。見えるなら子の記録を K 本出す(1 スレッドが K 本発行)。
[Shader("node")]
[NodeLaunch("thread")]
[NodeIsProgramEntry]
[NodeMaxRecursionDepth(31)]
void TraverseThread(
	ThreadNodeInputRecord<NodeRecord> input,
	[MaxRecords(kMaxFanout)] [NodeId("TraverseThread")] NodeOutput<NodeRecord> children)
{
	const uint node = input.Get().node;
	const uint depth = input.Get().depth;
	const float4 data = g_nodes[node];
	if (data.w < g_params.threshold)
	{
		return;
	}
	CountVisit(node);
	if (depth >= g_params.leafDepth)
	{
		CountLeaf(node);
		return;
	}
	const uint fanout = min(g_params.fanout, kMaxFanout);
	ThreadNodeOutputRecords<NodeRecord> records = children.GetThreadNodeOutputRecords(fanout);
	for (uint j = 0; j < fanout; ++j)
	{
		records.Get(j).node = node * fanout + 1 + j;
		records.Get(j).depth = depth + 1;
	}
	records.OutputComplete();
}

// 変種 B: broadcasting launch。1 記録 = 1 ノード = 1 グループ(K スレッド)。スレッド j が子 j を判定し、見えるなら子の記録を 1 本出す
// (Nanite 風の「グループ = ノード、スレッド = 子」)。入力の記録は親(判定済み)として扱い、根は判定しない。
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeIsProgramEntry]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(kMaxFanout, 1, 1)]
[NodeMaxRecursionDepth(31)]
void TraverseGroup(
	DispatchNodeInputRecord<NodeRecord> input,
	uint threadIndex : SV_GroupIndex,
	[MaxRecords(kMaxFanout)] [NodeId("TraverseGroup")] NodeOutput<NodeRecord> children)
{
	const uint parent = input.Get().node;
	const uint depth = input.Get().depth + 1;
	const uint fanout = min(g_params.fanout, kMaxFanout);
	const uint child = parent * fanout + 1 + threadIndex;
	bool visible = threadIndex < fanout;
	if (visible)
	{
		visible = g_nodes[child].w >= g_params.threshold;
	}
	if (visible)
	{
		CountVisit(child);
	}
	const bool leaf = depth >= g_params.leafDepth;
	if (visible && leaf)
	{
		CountLeaf(child);
	}
	const bool emit = visible && !leaf;
	ThreadNodeOutputRecords<NodeRecord> records = children.GetThreadNodeOutputRecords(emit ? 1 : 0);
	if (emit)
	{
		records.Get().node = child;
		records.Get().depth = depth;
	}
	records.OutputComplete();
}

// 変種 C: coalescing launch。1 グループ(32 スレッド)が記録を最大 4 本まとめて受け、スレッド = (記録, 子)で判定する
// (broadcasting の K=8 スレッドだと wave の 1/4 しか使わないので、4 ノード分を 1 wave に詰める)。
static const uint kCoalescedRecords = 4;

[Shader("node")]
[NodeLaunch("coalescing")]
[NodeIsProgramEntry]
[NumThreads(kCoalescedRecords * kMaxFanout, 1, 1)]
[NodeMaxRecursionDepth(31)]
void TraverseCoalesced(
	[MaxRecords(kCoalescedRecords)] GroupNodeInputRecords<NodeRecord> inputs,
	uint threadIndex : SV_GroupIndex,
	[MaxRecords(kCoalescedRecords * kMaxFanout)] [NodeId("TraverseCoalesced")] NodeOutput<NodeRecord> children)
{
	const uint slot = threadIndex / kMaxFanout;
	const uint j = threadIndex % kMaxFanout;
	const uint fanout = min(g_params.fanout, kMaxFanout);
	bool visible = slot < inputs.Count() && j < fanout;
	uint child = 0;
	uint depth = 0;
	if (visible)
	{
		child = inputs[slot].node * fanout + 1 + j;
		depth = inputs[slot].depth + 1;
		visible = g_nodes[child].w >= g_params.threshold;
	}
	if (visible)
	{
		CountVisit(child);
	}
	const bool leaf = depth >= g_params.leafDepth;
	if (visible && leaf)
	{
		CountLeaf(child);
	}
	const bool emit = visible && !leaf;
	ThreadNodeOutputRecords<NodeRecord> records = children.GetThreadNodeOutputRecords(emit ? 1 : 0);
	if (emit)
	{
		records.Get().node = child;
		records.Get().depth = depth;
	}
	records.OutputComplete();
}

// 平坦な基準: 木をたどらず、全ノードを 1 スレッド 1 ノードで読んで同じ原子加算をする(「全ノードに触る」費用の床)。
// lib_6_8 のコンパイル(-D ZEN_WORK_GRAPH_LIB)からは外す(ノード以外の export を状態オブジェクトへ持ち込まない)。
#if !defined(ZEN_WORK_GRAPH_LIB)
[numthreads(64, 1, 1)]
void CsFlat(uint3 id : SV_DispatchThreadID)
{
	const uint node = id.x;
	if (node >= g_params.nodeCount)
	{
		return;
	}
	const float4 data = g_nodes[node];
	if (data.w < g_params.threshold)
	{
		return;
	}
	CountVisit(node);
	// 葉 = 最深層のノード(暗黙配置なので index で分かる): 深さ d の最初の index は (K^d - 1) / (K - 1)。
	const uint fanout = g_params.fanout;
	uint firstLeaf = 0;
	for (uint d = 0; d < g_params.leafDepth; ++d)
	{
		firstLeaf = firstLeaf * fanout + 1;
	}
	if (node >= firstLeaf)
	{
		CountLeaf(node);
	}
}
#endif
