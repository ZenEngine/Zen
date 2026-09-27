using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ZenEditor.Effect.Compile;

namespace ZenEditor.Effect.Inspect
{
    /// <summary>
    /// ランタイムから届いた Part 1 つぶんの粒の生データ(EffectPreviewSnapshotMsg の中身。IPC の型に依存しない形)。
    /// 表示順 i の粒 = 保存属性 SoA の <see cref="Slots"/>[i] 番目、表示 SoA の i 番目。
    /// </summary>
    public sealed record EffectParticleSnapshotPart(
        uint Capacity, uint Alive, uint[] Slots, byte[] Particles, byte[] Display, bool Omitted);

    /// <summary>粒のスナップショット 1 回ぶん(Part の並び = 解析結果の Part の並び = ランタイムの Part の並び)。</summary>
    public sealed record EffectParticleSnapshot(uint Step, float Time, IReadOnlyList<EffectParticleSnapshotPart> Parts);

    /// <summary>表の列 1 つ(属性の成分 1 つ。float3 なら .x / .y / .z の 3 列)。</summary>
    public sealed record EffectParticleColumn(
        string Header, string Attribute, EffectAttributeClass Class, bool FromDisplay, int Component, EffectValueType Type, string Tip);

    /// <summary>表の行 = 粒 1 つ。<see cref="Values"/> は列ごとの数値(並べ替え用)、<see cref="Texts"/> は表示用。</summary>
    public sealed class EffectParticleRow
    {
        public EffectParticleRow(int index, uint slot, double[] values, string[] texts, bool hasNan)
        {
            Index = index;
            Slot = slot;
            Values = values;
            Texts = texts;
            HasNan = hasNan;
        }

        /// <summary>表示順(描画の instance id)。</summary>
        public int Index { get; }

        /// <summary>保存属性 SoA 上の位置(粒の置き場所。生きている間は変わらない)。</summary>
        public uint Slot { get; }

        public double[] Values { get; }

        public string[] Texts { get; }

        /// <summary>どれかの値が NaN / Inf。</summary>
        public bool HasNan { get; }
    }

    /// <summary>Part 1 つの属性スプレッドシート(列 = 属性の成分、行 = 生きている粒)。</summary>
    public sealed class EffectParticleSheet
    {
        public IReadOnlyList<EffectParticleColumn> Columns { get; init; } = Array.Empty<EffectParticleColumn>();

        public IReadOnlyList<EffectParticleRow> Rows { get; init; } = Array.Empty<EffectParticleRow>();

        public uint Alive { get; init; }

        public uint Capacity { get; init; }

        /// <summary>行数の上限で切った(<see cref="Alive"/> のうち先頭だけを表にした)。</summary>
        public bool Truncated { get; init; }

        public int NanRows { get; init; }

        /// <summary>読めなかった理由(レイアウトが合わない・大きすぎて送られなかった)。null = 読めた。</summary>
        public string? Problem { get; init; }
    }

    /// <summary>
    /// 粒の生データ → 属性スプレッドシート(EffectSystem.md §6)。属性の配置は cook と同じ解析結果(<see cref="EffectPartPlan"/>)で読む:
    /// 保存属性(Birth / State)は SoA の <c>StoredOffset + slot × 要素サイズ</c>、表示属性は表示 SoA の <c>DisplayOffset + i × 要素サイズ</c>。
    /// ランタイムの中身と解析結果の寸法(容量・バッファの大きさ)が違う = プレビューが別の版を流している → 読まずに理由を返す。
    /// </summary>
    public static class EffectParticleSheetBuilder
    {
        /// <summary>既定の行数の上限(表の作成と描画を軽く保つ)。</summary>
        public const int DefaultMaxRows = 4096;

        public static IReadOnlyList<EffectParticleColumn> ColumnsOf(EffectPartPlan plan)
        {
            var columns = new List<EffectParticleColumn>();
            IEnumerable<EffectAttributePlan> stored = plan.Attributes.Where(a => a.IsStored)
                .OrderBy(a => a.Class == EffectAttributeClass.Birth ? 0 : 1);
            foreach (EffectAttributePlan a in stored)
            {
                AddColumns(columns, a, fromDisplay: false, a.Name);
            }
            foreach (EffectAttributePlan a in plan.Attributes.Where(a => a.IsDisplayed).OrderBy(a => a.DisplayOffset))
            {
                // 保存もしている属性の表示値は別の列(Evaluate が上書きした値。例: 出生時の Color と寿命で変えた Color)。
                AddColumns(columns, a, fromDisplay: true, a.IsStored ? a.Name + " (display)" : a.Name);
            }
            return columns;
        }

        private static void AddColumns(List<EffectParticleColumn> columns, EffectAttributePlan a, bool fromDisplay, string name)
        {
            EffectAttributeClass cls = fromDisplay ? EffectAttributeClass.Display : a.Class;
            string tip = $"{a.Name} · {a.Type} · {cls}" + (a.Def.Description != null ? " — " + a.Def.Description : string.Empty)
                + (a.Def.DeclaredBy != null ? $" (declared by {a.Def.DeclaredBy})" : string.Empty);
            int count = EffectTypes.ComponentCount(a.Type);
            if (count == 1)
            {
                columns.Add(new EffectParticleColumn(name, a.Name, cls, fromDisplay, -1, a.Type, tip));
                return;
            }
            string suffixes = a.Type == EffectValueType.Float4 && a.Name.Contains("Color", StringComparison.Ordinal) ? "rgba" : "xyzw";
            for (int c = 0; c < count; c++)
            {
                columns.Add(new EffectParticleColumn($"{name}.{suffixes[c]}", a.Name, cls, fromDisplay, c, a.Type, tip));
            }
        }

        public static EffectParticleSheet Build(EffectPartPlan plan, EffectParticleSnapshotPart part, int maxRows = DefaultMaxRows)
        {
            IReadOnlyList<EffectParticleColumn> columns = ColumnsOf(plan);
            if (part.Omitted)
            {
                return new EffectParticleSheet
                {
                    Columns = columns, Alive = part.Alive, Capacity = part.Capacity,
                    Problem = "Too large to capture (the part's buffers exceed the transfer limit).",
                };
            }
            if (part.Capacity != (uint)plan.Capacity || part.Particles.Length < plan.ParticleBufferBytes
                || part.Display.Length < plan.DisplayBufferBytes)
            {
                return new EffectParticleSheet
                {
                    Columns = columns, Alive = part.Alive, Capacity = part.Capacity,
                    Problem = "The preview is running a different version of this effect. Turn on Live (or save), then capture again.",
                };
            }

            var attributes = plan.Attributes.ToDictionary(a => a.Name, StringComparer.Ordinal);
            int count = (int)Math.Min(Math.Min(part.Alive, (uint)part.Slots.Length), (uint)Math.Max(maxRows, 0));
            var rows = new List<EffectParticleRow>(count);
            int nanRows = 0;
            for (int i = 0; i < count; i++)
            {
                uint slot = part.Slots[i];
                var values = new double[columns.Count];
                var texts = new string[columns.Count];
                bool hasNan = false;
                for (int c = 0; c < columns.Count; c++)
                {
                    EffectParticleColumn column = columns[c];
                    EffectAttributePlan a = attributes[column.Attribute];
                    int size = a.ElementSize;
                    int component = Math.Max(column.Component, 0);
                    long offset = column.FromDisplay
                        ? a.DisplayOffset + (long)i * size + component * 4L
                        : a.StoredOffset + (long)slot * size + component * 4L;
                    byte[] source = column.FromDisplay ? part.Display : part.Particles;
                    if (slot >= part.Capacity || offset < 0 || offset + 4 > source.Length)
                    {
                        values[c] = double.NaN;
                        texts[c] = "?";
                        continue;
                    }
                    ReadOnlySpan<byte> word = source.AsSpan((int)offset, 4);
                    if (a.Type is EffectValueType.Uint)
                    {
                        uint u = BinaryPrimitives.ReadUInt32LittleEndian(word);
                        values[c] = u;
                        texts[c] = u.ToString(CultureInfo.InvariantCulture);
                    }
                    else
                    {
                        float f = BinaryPrimitives.ReadSingleLittleEndian(word);
                        values[c] = f;
                        texts[c] = Format(f);
                        hasNan |= !float.IsFinite(f);
                    }
                }
                if (hasNan)
                {
                    nanRows++;
                }
                rows.Add(new EffectParticleRow(i, slot, values, texts, hasNan));
            }
            return new EffectParticleSheet
            {
                Columns = columns,
                Rows = rows,
                Alive = part.Alive,
                Capacity = part.Capacity,
                Truncated = count < part.Alive,
                NanRows = nanRows,
            };
        }

        /// <summary>表の数値: 有効数字 4 桁程度(小さな値も 0 に潰さない)、NaN / Inf はそのまま見せる。</summary>
        public static string Format(float value)
        {
            if (float.IsNaN(value))
            {
                return "NaN";
            }
            if (float.IsInfinity(value))
            {
                return value > 0 ? "+Inf" : "-Inf";
            }
            float abs = Math.Abs(value);
            if (value == 0f)
            {
                return "0";
            }
            if (abs >= 1e5f || abs < 1e-3f)
            {
                return value.ToString("0.###e0", CultureInfo.InvariantCulture);
            }
            return value.ToString("0.####", CultureInfo.InvariantCulture);
        }
    }
}
