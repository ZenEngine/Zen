using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Effect.Modules;

namespace ZenEditor.Effect.Compile
{
    /// <summary>1 属性の分類と配置。</summary>
    public sealed class EffectAttributePlan
    {
        public required EffectAttributeDef Def { get; init; }
        public required EffectAttributeClass Class { get; init; }

        /// <summary>保存属性 SoA(particle buffer)での先頭バイト。保存しないなら -1。</summary>
        public int StoredOffset { get; set; } = -1;

        /// <summary>表示 SoA(display buffer)での先頭バイト。表示に載らないなら -1。</summary>
        public int DisplayOffset { get; set; } = -1;

        public bool IsStored => StoredOffset >= 0;
        public bool IsDisplayed => DisplayOffset >= 0;
        public string Name => Def.Name;
        public EffectValueType Type => Def.Type;
        public int ElementSize => EffectTypes.ByteSize(Def.Type);

        /// <summary>Input を出生時に取り込むための隠し属性か(<c>zfxIn_*</c>)。</summary>
        public bool IsCapturedInput { get; init; }
    }

    /// <summary>Effect の Input 1 つの配置(インスタンスごとの Input 領域)。</summary>
    public sealed record EffectInputPlan(EffectInput Input, int Offset)
    {
        public string CapturedAttributeName => "zfxIn_" + Input.Name;
    }

    /// <summary>パラメータ 1 つの値の取り方と配置。</summary>
    public sealed class EffectParamPlan
    {
        public required EffectModuleParam Param { get; init; }
        public required EffectParamSource Source { get; init; }

        /// <summary>定数・乱数範囲の下限・ランプの先頭(パラメータ領域のバイト位置)。Input なら -1。</summary>
        public int Offset { get; init; } = -1;

        /// <summary>乱数範囲の上限。</summary>
        public int MaxOffset { get; init; } = -1;

        public EffectInputPlan? Input { get; init; }

        /// <summary>Input を出生時の値で読む(隠し属性から)か。</summary>
        public bool ReadsCapturedInput { get; init; }

        /// <summary>乱数範囲の stream(モジュール内の乱数と重ならない帯域)。</summary>
        public uint RandomStream { get; init; }
    }

    /// <summary>スタック上の有効なモジュール 1 つ。</summary>
    public sealed class EffectModulePlan
    {
        public required EffectModuleInstance Instance { get; init; }
        public required EffectModuleSource Source { get; init; }

        /// <summary>このモジュールのソースを包む namespace(同じソースのインスタンスは共有)。</summary>
        public required string Namespace { get; init; }

        /// <summary>乱数の salt(インスタンスの Guid から。並べ替えても変わらない)。</summary>
        public required uint Salt { get; init; }

        public required IReadOnlyList<EffectParamPlan> Params { get; init; }

        public EffectStage Stage => Source.Stage;
    }

    /// <summary>
    /// Part 1 つの解析結果: 有効なモジュール列・属性の分類とレイアウト・パラメータ領域・Input 領域。
    /// コード生成とランタイム(E1)はこれだけを見る。
    /// </summary>
    public sealed class EffectPartPlan
    {
        public required EffectPart Part { get; init; }
        public required int Capacity { get; init; }
        public required IReadOnlyList<EffectModulePlan> Modules { get; init; }
        public required IReadOnlyList<EffectAttributePlan> Attributes { get; init; }
        public required IReadOnlyList<EffectInputPlan> Inputs { get; init; }

        /// <summary>保存属性 SoA の総バイト数(capacity 込み)。</summary>
        public required int ParticleBufferBytes { get; init; }

        /// <summary>表示 SoA の総バイト数(capacity 込み)。</summary>
        public required int DisplayBufferBytes { get; init; }

        /// <summary>パラメータ領域の初期内容(spawner 表 + 定数 + 乱数範囲 + ランプ標本)。値の変更はここだけを書き換える。</summary>
        public required byte[] ParamBlob { get; init; }

        /// <summary>Input 領域のバイト数(Effect で共通)。</summary>
        public required int InputBlockBytes { get; init; }

        /// <summary>Effect の Channel 名(番号 = 並び順。Effect で共通)。</summary>
        public IReadOnlyList<string> Channels { get; init; } = Array.Empty<string>();

        /// <summary>FromChannel で生まれる粒がある(隠し属性 zfxGeneration を持つ)。</summary>
        public bool HasGeneration { get; init; }

        /// <summary>list buffer のバイト数(ヘッダ + alive ×2 + dead)。</summary>
        /// <summary>リスト: ヘッダ + alive ×2 + dead + stillborn(生まれたフレームのうちに寿命が尽きた粒。各 capacity 語)。</summary>
        public int ListBufferBytes => (EffectLayoutConstants.ListHeaderWords + 4 * Capacity) * 4;

        public IEnumerable<EffectModulePlan> Stage(EffectStage stage) => Modules.Where(m => m.Stage == stage);

        public EffectAttributePlan? FindAttribute(string name) => Attributes.FirstOrDefault(a => a.Name == name);

        /// <summary>粒 1 つあたりの保存バイト数(容量を除く)。</summary>
        public int StoredBytesPerParticle => Attributes.Where(a => a.IsStored).Sum(a => a.ElementSize);
    }

    /// <summary>EffectSimulation.slang の定数(C# 側のミラー)。</summary>
    public static class EffectLayoutConstants
    {
        public const int ListHeaderWords = 64;
        /** 引数バッファ: Update / Init / Evaluate / Draw(4 語 × 4)+ Mesh Renderer の indexed draw(5 語 → 8 語 × 4 枠)。 */
        public const int ArgsWords = 52;
        public const int MaxMeshRenderersPerPart = 4;
        /** Ribbon Renderer のある Part の capacity の上限(並べ替えを 1 グループで行う)。 */
        public const int MaxRibbonCapacity = 2048;
        public const int MaxSpawners = 8;
        public const int SpawnerWords = 8;
        public const int SpawnerTableBytes = 16 + MaxSpawners * SpawnerWords * 4;
        public const int GroupSize = 64;
    }
}
