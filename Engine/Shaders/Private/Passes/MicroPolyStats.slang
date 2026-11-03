// マイクロポリゴンの描画量の表(stats.MicroPoly)。メッシュレットの集計(MeshletStats = stats.Meshlet と同じ GPU の計数)の直近の 1 フレームを
// S2H ミニフォントで画面の右上へ表として印字し、tonemap 後の LDR シーンカラーへプリマルチプライドアルファで合成する。
// 値はパス定数で受ける(C++ が読み戻した値 = MaxFramesInFlight フレーム前)。表の外の画素はすぐ抜ける(全画面の三角形でも安い)。
// 列 = 節(主ビュー: Main = 相 1 / Post = 相 2 / Total、影: カスケード 0〜3 / Total)、行 = 項目。Docs/Design/MeshletHierarchyCull.md §11。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Debug.S2h;

static const uint kMicroPolySections = 6; // C++ の MicroPolyStatsPass::kMaxSections と同じ
static const uint kMicroPolyRows = 14;
static const uint kLabelChars = 12;       // 行の名前の列の幅(文字)
static const uint kValueChars = 11;       // 値の列の幅(文字)

// パス定数(b2)。C++ は生成ミラー(.g.h の gMicroPolyStatsConstantsCB)を充填する。
struct MicroPolyStatsConstants
{
    uint sectionCount;   // 列の数(最後が Total のときは totalColumn = 1)
    uint viewKind;       // 0 = 主ビュー(Main / Post / Total)1 = 影の全カスケード(C0〜C3 / Total)2 = 影の 1 カスケード
    uint cascadeIndex;   // viewKind 2 のときのカスケード
    uint totalColumn;    // 1 = 最後の列は合計(Clusters / Tris / Verts の行だけ出す)
    uint2 origin;        // 表の左上(画素)
    uint2 size;          // 表の大きさ(画素)
    uint scale;          // 文字の倍率
    uint validMask;      // 列ごとの「値がある」(読み戻しがまだのビュー = 0 は "-")
    uint pad0;
    uint pad1;
    // 列ごとの隠す行(bit = 行)。相 2(Post)の Instances / Slots は相 1 のカウンタの写し = Main と同じ値なので隠す。
    uint4 hiddenRows[2];
    // 列ごとに 16 値(行の順): Instances, InstVisible, ClusterSlots, NodeVisits(葉を除く), NodeTests, Candidates, LeafVisits, ClustersSW, ClustersHW, Clusters,
    // Tris, Verts, Masked, RootClusters, 未使用 × 2
    uint4 values[kMicroPolySections * 4];
};
ConstantBuffer<MicroPolyStatsConstants> gMicroPolyStats : register(b2);

[shader("vertex")]
FullscreenVsOut VsMicroPolyStats(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

uint RowValue(uint section, uint row)
{
    const uint flat = section * 16 + row;
    const uint4 v = gMicroPolyStats.values[flat / 4];
    const uint lane = flat % 4;
    return lane == 0 ? v.x : (lane == 1 ? v.y : (lane == 2 ? v.z : v.w));
}

uint DigitCount(uint value)
{
    uint digits = 1;
    [loop]
    while (value >= 10)
    {
        value /= 10;
        ++digits;
    }
    return digits;
}

// 値を列の右端にそろえて印字する。
void PrintValueRight(inout ContextGather ui, uint value)
{
    s2h_printSpace(ui, float(kValueChars - 1 - min(DigitCount(value), kValueChars - 1)));
    s2h_printInt(ui, int(min(value, 0x7FFFFFFFu)));
    s2h_printSpace(ui, 1.0);
}

// 空欄(右端に "-")。
void PrintDashRight(inout ContextGather ui)
{
    s2h_printSpace(ui, float(kValueChars - 2));
    s2h_printTxt(ui, _MINUS);
    s2h_printSpace(ui, 1.0);
}

// 行の名前(意味が分かりやすい方を選ぶ: UE の NaniteStats と同じで明確な語はそのまま、曖昧なものは Zen の語)。右寄せで kLabelChars 文字。
void PrintRowLabel(inout ContextGather ui, uint row)
{
    switch (row)
    {
    case 0: s2h_printSpace(ui, 3.0); s2h_printTxt(ui, _I, _n, _s, _t, _a, _n); s2h_printTxt(ui, _c, _e, _s); break;             // Instances(視錐台を通った。遮蔽は見ない)
    case 1: s2h_printSpace(ui, 1.0); s2h_printTxt(ui, _I, _n, _s, _t, _V, _i); s2h_printTxt(ui, _s, _i, _b, _l, _e); break;    // InstVisible(根の遮蔽を通った)
    case 2: s2h_printTxt(ui, _C, _l, _u, _s, _t, _e); s2h_printTxt(ui, _r, _S, _l, _o, _t, _s); break;                         // ClusterSlots
    case 3: s2h_printSpace(ui, 2.0); s2h_printTxt(ui, _N, _o, _d, _e, _V, _i); s2h_printTxt(ui, _s, _i, _t, _s); break;        // NodeVisits(訪ねた = 残って処理された内部ノード。根を含み、葉は除く = LeafVisits)
    case 4: s2h_printSpace(ui, 3.0); s2h_printTxt(ui, _N, _o, _d, _e, _T, _e); s2h_printTxt(ui, _s, _t, _s); break;            // NodeTests(判定したノード。落ちた子を含む)
    case 5: s2h_printSpace(ui, 2.0); s2h_printTxt(ui, _C, _a, _n, _d, _i, _d); s2h_printTxt(ui, _a, _t, _e, _s); break;        // Candidates(判定したクラスタ)
    case 6: s2h_printSpace(ui, 2.0); s2h_printTxt(ui, _L, _e, _a, _f, _V, _i); s2h_printTxt(ui, _s, _i, _t, _s); break;        // LeafVisits(訪ねた葉 = DAG のグループ)
    case 7: s2h_printSpace(ui, 2.0); s2h_printTxt(ui, _C, _l, _u, _s, _t, _e); s2h_printTxt(ui, _r, _s, _S, _W); break;        // ClustersSW
    case 8: s2h_printSpace(ui, 2.0); s2h_printTxt(ui, _C, _l, _u, _s, _t, _e); s2h_printTxt(ui, _r, _s, _H, _W); break;        // ClustersHW
    case 9: s2h_printSpace(ui, 4.0); s2h_printTxt(ui, _C, _l, _u, _s, _t, _e); s2h_printTxt(ui, _r, _s); break;                // Clusters
    case 10: s2h_printSpace(ui, 8.0); s2h_printTxt(ui, _T, _r, _i, _s); break;                                                 // Tris
    case 11: s2h_printSpace(ui, 7.0); s2h_printTxt(ui, _V, _e, _r, _t, _s); break;                                             // Verts
    case 12: s2h_printSpace(ui, 6.0); s2h_printTxt(ui, _M, _a, _s, _k, _e, _d); break;                                         // Masked
    default: s2h_printTxt(ui, _R, _o, _o, _t, _C, _l); s2h_printTxt(ui, _u, _s, _t, _e, _r, _s); break;                        // RootClusters(根のクラスタ)
    }
}

// 列の見出し(右寄せ)。
void PrintSectionTitle(inout ContextGather ui, uint section)
{
    const bool total = gMicroPolyStats.totalColumn != 0 && section + 1 == gMicroPolyStats.sectionCount;
    if (total)
    {
        s2h_printSpace(ui, float(kValueChars - 6));
        s2h_printTxt(ui, _T, _o, _t, _a, _l);
    }
    else if (gMicroPolyStats.viewKind == 0)
    {
        s2h_printSpace(ui, float(kValueChars - 5));
        if (section == 0)
        {
            s2h_printTxt(ui, _M, _a, _i, _n);
        }
        else
        {
            s2h_printTxt(ui, _P, _o, _s, _t);
        }
    }
    else
    {
        const uint cascade = gMicroPolyStats.viewKind == 2 ? gMicroPolyStats.cascadeIndex : section;
        s2h_printSpace(ui, float(kValueChars - 9));
        s2h_printTxt(ui, _C, _a, _s, _c, _a, _d);
        s2h_printTxt(ui, _e, _0 + cascade);
    }
    s2h_printSpace(ui, 1.0);
}

[shader("pixel")]
float4 PsMicroPolyStats(FullscreenVsOut input) : SV_Target0
{
    const float2 pixel = input.position.xy;
    const float2 lo = float2(gMicroPolyStats.origin);
    const float2 hi = lo + float2(gMicroPolyStats.size);
    if (any(pixel < lo) || any(pixel >= hi))
    {
        discard; // 表の外(合成しない)
    }

    ContextGather s2h;
    s2h_init(s2h, pixel);
    s2h_setScale(s2h, float(gMicroPolyStats.scale));
    const float line = s2h_fontSize() * float(gMicroPolyStats.scale);
    s2h_setCursor(s2h, lo + float2(line * 0.5, line * 0.5));

    // 見出し: MicroPoly <ビュー>
    s2h.textColor = float4(1.0, 0.85, 0.2, 1.0);
    s2h_printTxt(s2h, _M, _i, _c, _r, _o, _P);
    s2h_printTxt(s2h, _o, _l, _y, _SPACE);
    if (gMicroPolyStats.viewKind == 0)
    {
        s2h_printTxt(s2h, _P, _r, _i, _m, _a, _r);
        s2h_printTxt(s2h, _y);
    }
    else
    {
        s2h_printTxt(s2h, _S, _h, _a, _d, _o, _w);
    }
    s2h_printLF(s2h);

    // 列の見出し
    s2h_printSpace(s2h, float(kLabelChars + 1));
    for (uint section = 0; section < gMicroPolyStats.sectionCount; ++section)
    {
        PrintSectionTitle(s2h, section);
    }
    s2h_printLF(s2h);

    for (uint row = 0; row < kMicroPolyRows; ++row)
    {
        s2h.textColor = float4(1.0, 0.85, 0.2, 1.0);
        PrintRowLabel(s2h, row);
        s2h_printSpace(s2h, 1.0);
        s2h.textColor = float4(0.95, 0.95, 0.95, 1.0);
        for (uint section = 0; section < gMicroPolyStats.sectionCount; ++section)
        {
            const bool total = gMicroPolyStats.totalColumn != 0 && section + 1 == gMicroPolyStats.sectionCount;
            const bool valid = (gMicroPolyStats.validMask & (1u << section)) != 0;
            // 合計の列は ClustersSW / ClustersHW / Clusters / Tris / Verts の行(7〜11)だけ(他のビューと足せない数は出さない)。
            const uint4 hiddenWord = gMicroPolyStats.hiddenRows[section / 4];
            const uint lane = section % 4;
            const uint hidden = lane == 0 ? hiddenWord.x : (lane == 1 ? hiddenWord.y : (lane == 2 ? hiddenWord.z : hiddenWord.w));
            const bool shown = valid && (!total || (row >= 7 && row <= 11)) && (hidden & (1u << row)) == 0;
            if (shown)
            {
                PrintValueRight(s2h, RowValue(section, row));
            }
            else
            {
                PrintDashRight(s2h);
            }
        }
        s2h_printLF(s2h);
    }

    // 背景(半透明の黒)の上に文字。プリマルチプライド(One / InvSrcAlpha 合成)。
    const float4 background = float4(0.0, 0.0, 0.0, 0.55);
    const float4 text = s2h.dstColor;
    return float4(text.rgb + background.rgb * (1.0 - text.a), text.a + background.a * (1.0 - text.a));
}
