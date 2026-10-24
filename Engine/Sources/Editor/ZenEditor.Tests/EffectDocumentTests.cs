using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>Effect エディタの編集モデル(EffectDocument。UI 非依存)。1 操作 = Undo 1 件、スナップショットで往復できること。</summary>
    public class EffectDocumentTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static (EffectDocument Doc, List<EffectEdit> Edits) Open(EffectAsset? asset = null)
        {
            var doc = new EffectDocument(asset ?? EffectPresets.Sparks(), Library);
            var edits = new List<EffectEdit>();
            doc.EditCommitted += edits.Add;
            return (doc, edits);
        }

        [Fact]
        public void AddModule_GoesToTheEndOfItsStageLane_AndUndoRestores()
        {
            (EffectDocument doc, List<EffectEdit> edits) = Open();
            EffectPart part = doc.Asset.Parts[0];
            int initCount = doc.ModulesIn(part, EffectStage.Init).Count;
            EffectModuleInstance added = doc.AddModule(part.Id, "Zen.InitialRotation");

            EffectEdit edit = Assert.Single(edits);
            IReadOnlyList<EffectModuleInstance> lane = doc.ModulesIn(part, EffectStage.Init);
            Assert.Equal(initCount + 1, lane.Count);
            Assert.Same(added, lane[^1]);
            // 保存順でも Init の欄の直後(Update の行より前)に入る
            int at = part.Behavior.IndexOf(added);
            Assert.All(part.Behavior.Take(at), m => Assert.Equal(EffectStage.Init, doc.StageOf(m)));

            doc.Restore(edit.Before);
            Assert.Equal(initCount, doc.ModulesIn(doc.Asset.Parts[0], EffectStage.Init).Count);
            doc.Restore(edit.After);
            Assert.Contains(doc.Asset.Parts[0].Behavior, m => m.Id == added.Id);
        }

        [Fact]
        public void NoOpEdit_IsNotRecorded()
        {
            (EffectDocument doc, List<EffectEdit> edits) = Open();
            EffectPart part = doc.Asset.Parts[0];
            doc.RenamePart(part.Id, part.Name);
            doc.MoveModuleWithinStage(part.Id, doc.ModulesIn(part, EffectStage.Init)[0].Id, -1); // 欄の先頭をさらに上へ
            Assert.Empty(edits);
        }

        [Fact]
        public void Gesture_CollapsesIntermediateValuesIntoOneEdit_CancelRestores()
        {
            (EffectDocument doc, List<EffectEdit> edits) = Open();
            EffectPart part = doc.Asset.Parts[0];
            EffectModuleInstance drag = part.Behavior.First(m => m.Module == "Zen.Drag");
            int changes = 0;
            doc.Changed += () => changes++;

            doc.BeginGesture();
            for (int i = 1; i <= 5; i++)
            {
                doc.EditParam(part.Id, drag.Id, "drag", v => v.Value = new Vector4(i, 0f, 0f, 0f));
            }
            doc.EndGesture("Drag drag");
            EffectEdit edit = Assert.Single(edits);
            Assert.Equal("Drag drag", edit.Label);
            Assert.True(changes >= 5);
            Assert.Equal(5f, drag.Params.Single(p => p.Name == "drag").Value.X);

            doc.BeginGesture();
            doc.EditParam(part.Id, drag.Id, "drag", v => v.Value = new Vector4(99f, 0f, 0f, 0f));
            doc.EndGesture("Drag drag", cancel: true);
            Assert.Single(edits);
            Assert.Equal(5f, doc.FindModule(part.Id, drag.Id)!.Params.Single(p => p.Name == "drag").Value.X);
        }

        [Fact]
        public void EditParam_CreatesOverrideFromModuleDefault_ResetRemovesIt()
        {
            (EffectDocument doc, _) = Open();
            EffectPart part = doc.Asset.Parts[0];
            EffectModuleInstance gravity = part.Behavior.First(m => m.Module == "Zen.Gravity");
            Assert.False(Assert.Single(doc.ParamsOf(gravity)).IsOverridden);

            doc.EditParam(part.Id, gravity.Id, "acceleration", v => v.Source = EffectParamSource.RandomRange);
            EffectParamRow row = Assert.Single(doc.ParamsOf(gravity));
            Assert.True(row.IsOverridden);
            Assert.Equal(new Vector4(0f, -9.8f, 0f, 0f), row.Override!.Value); // 既定値から始まる
            Assert.Equal(row.Override.Value, row.Override.Max);

            doc.ResetParam(part.Id, gravity.Id, "acceleration");
            Assert.False(Assert.Single(doc.ParamsOf(gravity)).IsOverridden);
        }

        [Fact]
        public void DuplicatePart_GetsFreshIdsAndUniqueName_AndStillCompiles()
        {
            (EffectDocument doc, _) = Open();
            EffectPart source = doc.Asset.Parts[0];
            EffectPart copy = doc.DuplicatePart(source.Id);
            Assert.NotEqual(source.Id, copy.Id);
            Assert.NotEqual(source.Name, copy.Name);
            Assert.Empty(source.Behavior.Select(m => m.Id).Intersect(copy.Behavior.Select(m => m.Id)));
            Assert.DoesNotContain(doc.Analyze("Dup"), d => d.Severity == EffectDiagnosticSeverity.Error);
        }

        [Fact]
        public void ApplyText_ReplacesContentsAsOneEdit()
        {
            (EffectDocument doc, List<EffectEdit> edits) = Open();
            string text = doc.ToText().Replace("capacity = 512", "capacity = 64");
            var diagnostics = new List<EffectDiagnostic>();
            Assert.True(doc.ApplyText(text, diagnostics), string.Join("\n", diagnostics));
            Assert.Equal(64, doc.Asset.Parts[0].Capacity);
            Assert.Single(edits);
            Assert.False(doc.ApplyText("parts = [[[", diagnostics));
            Assert.Single(edits);
        }
    }
}
