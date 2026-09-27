using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Inspect;
using ZenEditor.Effect.Modules;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 属性スプレッドシート(EffectSystem.md §6): ランタイムから届いた生のバッファを、cook と同じ解析結果の配置で表にする。
    /// 保存属性は alive 列の slot で、表示属性は表示順で引く。寸法が合わなければ読まずに理由を返す。
    /// </summary>
    public class EffectParticleSheetTests
    {
        private static EffectPartPlan SmokePlan()
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset asset = EffectPresets.MovingSmoke();
            EffectPartPlan? plan = EffectPartAnalyzer.Analyze(asset, asset.Parts[0], EffectModuleLibrary.Load(), diagnostics);
            Assert.True(plan != null, string.Join("\n", diagnostics));
            return plan!;
        }

        /// <summary>保存 SoA / 表示 SoA に「属性ごとに見分けられる値」を書いた生データを作る(粒 k の値 = 属性番号 × 1000 + k + 成分 / 10)。</summary>
        private static EffectParticleSnapshotPart Synthesize(EffectPartPlan plan, uint[] slots)
        {
            var particles = new byte[plan.ParticleBufferBytes];
            var display = new byte[plan.DisplayBufferBytes];
            for (int a = 0; a < plan.Attributes.Count; a++)
            {
                EffectAttributePlan attribute = plan.Attributes[a];
                int components = EffectTypes.ComponentCount(attribute.Type);
                if (attribute.IsStored)
                {
                    foreach (uint slot in slots)
                    {
                        for (int c = 0; c < components; c++)
                        {
                            Write(particles, attribute.StoredOffset + (int)slot * attribute.ElementSize + c * 4, attribute.Type,
                                a * 1000 + slot + c / 10.0);
                        }
                    }
                }
                if (attribute.IsDisplayed)
                {
                    for (int i = 0; i < slots.Length; i++)
                    {
                        for (int c = 0; c < components; c++)
                        {
                            Write(display, attribute.DisplayOffset + i * attribute.ElementSize + c * 4, attribute.Type,
                                -(a * 1000 + i + c / 10.0));
                        }
                    }
                }
            }
            return new EffectParticleSnapshotPart((uint)plan.Capacity, (uint)slots.Length, slots, particles, display, Omitted: false);
        }

        private static void Write(byte[] buffer, int offset, EffectValueType type, double value)
        {
            if (type == EffectValueType.Uint)
            {
                BinaryPrimitives.WriteUInt32LittleEndian(buffer.AsSpan(offset, 4), (uint)Math.Abs(value));
            }
            else
            {
                BinaryPrimitives.WriteSingleLittleEndian(buffer.AsSpan(offset, 4), (float)value);
            }
        }

        [Fact]
        public void StoredAttributes_AreReadThroughTheAliveSlot_DisplayByOrder()
        {
            EffectPartPlan plan = SmokePlan();
            uint[] slots = { 7, 2, 30 }; // 表示順と置き場所は一致しない(dead から取り出した順)
            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(plan, Synthesize(plan, slots));

            Assert.Null(sheet.Problem);
            Assert.Equal(3, sheet.Rows.Count);
            Assert.Equal(new uint[] { 7, 2, 30 }, sheet.Rows.Select(r => r.Slot).ToArray());

            int positionIndex = plan.Attributes.ToList().FindIndex(a => a.Name == EffectStandardAttributes.Position);
            EffectAttributePlan position = plan.Attributes[positionIndex];
            Assert.True(position.IsStored && position.IsDisplayed);

            // 保存の Position.y(成分 1)は slot の値、表示の Position.y は表示順の値(別の列)。
            int storedY = sheet.Columns.ToList().FindIndex(c => c.Attribute == "Position" && !c.FromDisplay && c.Component == 1);
            int shownY = sheet.Columns.ToList().FindIndex(c => c.Attribute == "Position" && c.FromDisplay && c.Component == 1);
            Assert.True(storedY >= 0 && shownY >= 0);
            Assert.Equal("Position.y", sheet.Columns[storedY].Header);
            Assert.Equal("Position (display).y", sheet.Columns[shownY].Header);
            for (int i = 0; i < slots.Length; i++)
            {
                Assert.Equal(positionIndex * 1000 + slots[i] + 0.1, sheet.Rows[i].Values[storedY], 3);
                Assert.Equal(-(positionIndex * 1000 + i + 0.1), sheet.Rows[i].Values[shownY], 3);
            }
            // Birth の列が State の列より前(出生時の値 → 変化する値 → 表示の順)。
            int lastBirth = sheet.Columns.ToList().FindLastIndex(c => c.Class == EffectAttributeClass.Birth);
            int firstState = sheet.Columns.ToList().FindIndex(c => c.Class == EffectAttributeClass.State);
            Assert.True(lastBirth < firstState);
        }

        [Fact]
        public void NanValues_AreCounted_AndShownAsText()
        {
            EffectPartPlan plan = SmokePlan();
            EffectParticleSnapshotPart part = Synthesize(plan, new uint[] { 0, 1 });
            EffectAttributePlan position = plan.FindAttribute(EffectStandardAttributes.Position)!;
            BinaryPrimitives.WriteSingleLittleEndian(part.Particles.AsSpan(position.StoredOffset + 1 * position.ElementSize, 4), float.NaN);

            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(plan, part);
            Assert.Equal(1, sheet.NanRows);
            Assert.False(sheet.Rows[0].HasNan);
            Assert.True(sheet.Rows[1].HasNan);
            Assert.Contains("NaN", sheet.Rows[1].Texts);
        }

        [Fact]
        public void DifferentLayout_IsReported_NotMisread()
        {
            EffectPartPlan plan = SmokePlan();
            EffectParticleSnapshotPart part = Synthesize(plan, new uint[] { 0 });
            var smaller = part with { Particles = part.Particles.AsSpan(0, part.Particles.Length / 2).ToArray() };
            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(plan, smaller);
            Assert.NotNull(sheet.Problem);
            Assert.Empty(sheet.Rows);

            var otherCapacity = part with { Capacity = part.Capacity + 1 };
            Assert.NotNull(EffectParticleSheetBuilder.Build(plan, otherCapacity).Problem);

            var omitted = part with { Omitted = true };
            Assert.Contains("Too large", EffectParticleSheetBuilder.Build(plan, omitted).Problem);
        }

        [Fact]
        public void Rows_AreLimited_AndTruncationIsReported()
        {
            EffectPartPlan plan = SmokePlan();
            uint[] slots = Enumerable.Range(0, 10).Select(i => (uint)i).ToArray();
            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(plan, Synthesize(plan, slots), maxRows: 4);
            Assert.Equal(4, sheet.Rows.Count);
            Assert.True(sheet.Truncated);
            Assert.Equal(10u, sheet.Alive);
        }

        [Fact]
        public void Format_KeepsSmallValues_AndShowsNonFinite()
        {
            Assert.Equal("0", EffectParticleSheetBuilder.Format(0f));
            Assert.Equal("1.25", EffectParticleSheetBuilder.Format(1.25f));
            Assert.Equal("5e-5", EffectParticleSheetBuilder.Format(5e-5f));
            Assert.Equal("NaN", EffectParticleSheetBuilder.Format(float.NaN));
            Assert.Equal("-Inf", EffectParticleSheetBuilder.Format(float.NegativeInfinity));
        }
    }
}
