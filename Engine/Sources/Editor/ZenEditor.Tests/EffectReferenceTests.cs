using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Cook;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Effect の参照(EffectSystem.md §1-1)。合格条件 = 同じ煙を 2 回参照し、色(Input)と位置を別々に設定する。
    /// 2 つは乱数がずれ、元の煙を直すと両方に反映される(cook が参照先を依存として記録する)。
    /// 加えて: カーネルが実際に共有されること、Channel が参照ごとに分かれること、並べ替え・追加で既存の乱数が変わらないこと、
    /// 入れ子と自分自身の参照を拒むこと。
    /// </summary>
    public class EffectReferenceTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        /// <summary>色を Input "Tint"(出生時に取り込む)で受ける煙。</summary>
        private static EffectAsset TintedSmoke()
        {
            EffectAsset smoke = EffectPresets.MovingSmoke();
            smoke.Inputs.Add(new EffectInput { Name = "Tint", Type = EffectValueType.Float4, Default = new Vector4(1f, 1f, 1f, 1f) });
            EffectModuleInstance color = smoke.Parts[0].Behavior.First(m => m.Module == "Zen.InitialColor");
            color.Params.Clear();
            color.Params.Add(EffectPresets.Input("color", "Tint", EffectInputCapture.Birth));
            return smoke;
        }

        private sealed class Store
        {
            public readonly Dictionary<AssetId, (EffectAsset Asset, string Name)> Assets = new();

            public AssetId Add(EffectAsset asset, string name)
            {
                AssetId id = AssetId.New();
                Assets[id] = (asset, name);
                return id;
            }

            public EffectReferenceTarget? Resolve(AssetId id) =>
                Assets.TryGetValue(id, out var entry) ? new EffectReferenceTarget(entry.Asset, entry.Name) : null;
        }

        private static EffectReference Reference(AssetId effect, string name, Vector3 position, Vector4? tint = null)
        {
            var reference = new EffectReference { Effect = effect, Name = name, Position = position };
            if (tint is { } t)
            {
                reference.Inputs.Add(new EffectReferenceInput { Name = "Tint", Source = EffectReferenceInputSource.Constant, Value = t });
            }
            return reference;
        }

        private static EffectCompileResult Compile(EffectAsset asset, Store store, bool shaders = false, AssetId self = default) =>
            new EffectCompiler(Library).Compile(asset, "Parent", new EffectCompileOptions
            {
                CompileShaders = shaders,
                ResolveReference = store.Resolve,
                SelfId = self,
            });

        private static void AssertNoErrors(EffectCompileResult result) =>
            Assert.False(result.HasErrors, string.Join("\n", result.Diagnostics));

        private static Vector4 ReadSlot(byte[] block, uint offset) => new(
            BitConverter.ToSingle(block, (int)offset), BitConverter.ToSingle(block, (int)offset + 4),
            BitConverter.ToSingle(block, (int)offset + 8), BitConverter.ToSingle(block, (int)offset + 12));

        // ---- 合格条件 ----

        [Fact]
        public void SameSmokeTwice_SeparateColorPositionAndRandom_SameGeneratedSource()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var parent = new EffectAsset();
            parent.References.Add(Reference(smoke, "Red", new Vector3(-1f, 0f, 0f), new Vector4(1f, 0.1f, 0.1f, 1f)));
            parent.References.Add(Reference(smoke, "Blue", new Vector3(1f, 0f, 0f), new Vector4(0.1f, 0.1f, 1f, 1f)));

            EffectCompileResult result = Compile(parent, store);
            AssertNoErrors(result);
            Assert.Equal(2, result.Parts.Count);
            EffectPartCompileResult red = result.Parts[0], blue = result.Parts[1];

            // 参照ごとに違うのは Part 定数だけ(配置・seed の salt・Input の先頭)。
            Assert.NotEqual(red.Placement!.SeedSalt, blue.Placement!.SeedSalt);
            Assert.NotEqual(0u, red.Placement.SeedSalt);
            Assert.NotEqual(red.Placement.InputBase, blue.Placement.InputBase);
            Assert.Equal(new Vector3(-1f, 0f, 0f), red.Placement.LocalToParent.TransformPoint(default));
            Assert.Equal(new Vector3(1f, 0f, 0f), blue.Placement.LocalToParent.TransformPoint(default));
            Assert.Equal("Red/Smoke", red.DisplayName);

            // 生成ソースは同じ(= カーネルは 1 組)。Input は参照先のレイアウトの相対オフセットで読む。
            Assert.Equal(red.Source.Text, blue.Source.Text);
            Assert.Equal(red.Plan.ParamBlob, blue.Plan.ParamBlob);

            // 色は参照ごとの Input ブロックに入る(親に Input は無い = ゲームへの窓口は親の Inputs だけ)。
            Assert.Empty(result.Inputs);
            EffectInputPlan tint = red.Plan.Inputs.First(i => i.Input.Name == "Tint");
            Assert.Equal(new Vector4(1f, 0.1f, 0.1f, 1f), ReadSlot(result.InputInitial, red.Placement.InputBase + (uint)tint.Offset));
            Assert.Equal(new Vector4(0.1f, 0.1f, 1f, 1f), ReadSlot(result.InputInitial, blue.Placement.InputBase + (uint)tint.Offset));
            // 結び付けていない Input は参照先の既定値。
            EffectInputPlan strength = red.Plan.Inputs.First(i => i.Input.Name == "Strength");
            Assert.Equal(1f, ReadSlot(result.InputInitial, blue.Placement.InputBase + (uint)strength.Offset).X);
        }

        [Fact]
        public void SameSmokeTwice_KernelsAreSharedInTheCookedProduct()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var parent = new EffectAsset();
            parent.References.Add(Reference(smoke, "A", new Vector3(-1f, 0f, 0f)));
            parent.References.Add(Reference(smoke, "B", new Vector3(1f, 0f, 0f)));
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectReferenceTest", "shared.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(parent, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Parent",
                output, Library, out string? failure, resolveReference: store.Resolve);
            Assert.True(result != null, failure);
            AssertNoErrors(result!);

            // 実際に DXIL が同じか(推測ではなく中身で確かめる)。CAS は同じ内容を 1 つの chunk にまとめる。
            foreach (string entry in EffectCodeGenerator.GeneratedEntries)
            {
                Assert.Equal(result.Parts[0].Kernels[entry], result.Parts[1].Kernels[entry]);
            }
            var bulk = new List<AssetFile.BulkChunkData>();
            var writer = EffectCooker.Build(parent, result, bulk);
            Assert.Equal(2, writer.Parts.Count);
            Assert.NotEqual(writer.Parts[0].Id, writer.Parts[1].Id);
            Assert.NotEqual(writer.Parts[0].SeedSalt, writer.Parts[1].SeedSalt);
            Assert.Equal(-1f, writer.Parts[0].PlacementPosition.X);
            Assert.Equal(1f, writer.Parts[1].PlacementPosition.X);
            byte[] Dxil(uint chunk) => bulk[(int)chunk].Bytes;
            Assert.Equal(Dxil(writer.Parts[0].UpdateChunk), Dxil(writer.Parts[1].UpdateChunk));
            Assert.Equal(Dxil(writer.Parts[0].EvaluateChunk), Dxil(writer.Parts[1].EvaluateChunk));

            // 参照先を単独でコンパイルしたときとも同じカーネル(生成コードが展開先に依らない)。
            EffectCompileResult alone = compiler.Compile(store.Assets[smoke].Asset, "FX_Smoke");
            Assert.Equal(alone.Parts[0].Kernels[EffectCodeGenerator.EntryUpdate], result.Parts[0].Kernels[EffectCodeGenerator.EntryUpdate]);
        }

        [Fact]
        public void EditingTheSource_ChangesBothReferences()
        {
            var store = new Store();
            EffectAsset smokeAsset = TintedSmoke();
            AssetId smoke = store.Add(smokeAsset, "FX_Smoke");
            var parent = new EffectAsset();
            parent.References.Add(Reference(smoke, "A", default));
            parent.References.Add(Reference(smoke, "B", new Vector3(2f, 0f, 0f)));
            EffectCompileResult before = Compile(parent, store);

            smokeAsset.Parts[0].Behavior.First(m => m.Module == "Zen.Drag").Params[0].Value = new Vector4(4f, 0f, 0f, 0f);
            EffectCompileResult after = Compile(parent, store);
            AssertNoErrors(after);
            Assert.NotEqual(before.Parts[0].Plan.ParamBlob, after.Parts[0].Plan.ParamBlob);
            Assert.NotEqual(before.Parts[1].Plan.ParamBlob, after.Parts[1].Plan.ParamBlob);
            Assert.Equal(after.Parts[0].Plan.ParamBlob, after.Parts[1].Plan.ParamBlob);
        }

        [Fact]
        public void Cook_RecordsTheReferencedSourceAsDependency_AndDoesNotImportIt()
        {
            if (!new EffectCompiler(Library).ShaderCompiler.IsAvailable)
            {
                return;
            }
            string dir = Path.Combine(Path.GetTempPath(), "ZenEffectReferenceCook", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            var types = new AssetTypeRegistry();
            EffectContribution.Register(types);
            var serializer = new AssetSerializer(types);
            AssetId smokeId = AssetId.New();
            string smokePath = Path.Combine(dir, "FX_Smoke.znasset");
            File.WriteAllBytes(smokePath, serializer.Write(TintedSmoke(), smokeId, editorMetadata: null));
            var parent = new EffectAsset();
            parent.References.Add(Reference(smokeId, "A", default));
            string parentPath = Path.Combine(dir, "FX_Parent.znasset");
            File.WriteAllBytes(parentPath, serializer.Write(parent, AssetId.New(), editorMetadata: null));

            var context = new AssetCookContext
            {
                AssetFilePath = parentPath,
                OutputPath = Path.Combine(dir, "FX_Parent.cooked.znasset"),
                DependencyPathResolver = id => id == smokeId ? smokePath : null,
            };
            AssetCookResult result = AssetCookDriver.Cook(new EffectCooker(types), context);
            Assert.True(result.Success, string.Join("\n", result.Errors));
            // 参照先を直すと親も再 cook される(マニフェストの依存)。ランタイムは参照先を別にロードしない。
            Assert.Contains(context.SourceDependencies, d => string.Equals(d.Path, Path.GetFullPath(smokePath), StringComparison.OrdinalIgnoreCase));
            Assert.Contains(smokeId, context.ConsumedSourceIds);
            Assert.True(AssetFile.TryReadHeader(context.OutputPath, out AssetFileHeader header));
            Assert.DoesNotContain(header.Imports, i => i.Id == smokeId);
        }

        // ---- Channel の分離 ----

        [Fact]
        public void ChannelsOfAReferencedEffect_AreSeparatedPerReference()
        {
            var store = new Store();
            AssetId debris = store.Add(EffectPresets.Debris(), "FX_Debris");
            var parent = new EffectAsset();
            parent.Channels.Add(new EffectChannelDef { Name = "Own" });
            parent.References.Add(Reference(debris, "Left", new Vector3(-2f, 0f, 0f)));
            parent.References.Add(Reference(debris, "Right", new Vector3(2f, 0f, 0f)));

            EffectCompileResult result = Compile(parent, store);
            AssertNoErrors(result);
            Assert.Equal(3, result.ChannelCount); // 親 1 + 参照ごとに 1
            Assert.Equal(new[] { "Own", "Left/Impacts", "Right/Impacts" }, result.ChannelNames);

            // FromChannel が読む番号(spawner 0 の a = パラメータ領域 +20)と、衝突が書く番号が参照ごとに違う。
            EffectPartCompileResult[] sparks = result.Parts
                .Where(p => p.Plan.Part.Spawn.Any(s => s.Kind == EffectSpawnerKind.FromChannel)).ToArray();
            Assert.Equal(2, sparks.Length);
            Assert.Equal(1f, BitConverter.ToSingle(sparks[0].Plan.ParamBlob, 20));
            Assert.Equal(2f, BitConverter.ToSingle(sparks[1].Plan.ParamBlob, 20));
            EffectPartCompileResult[] chunks = result.Parts.Where(p => !sparks.Contains(p)).ToArray();
            Assert.NotEqual(chunks[0].Plan.ParamBlob, chunks[1].Plan.ParamBlob);
            // 番号はパラメータ領域だけ = 生成コードは同じ。
            Assert.Equal(sparks[0].Source.Text, sparks[1].Source.Text);
            Assert.Equal(chunks[0].Source.Text, chunks[1].Source.Text);
        }

        [Fact]
        public void TooManyChannelsInTotal_IsAnError()
        {
            var store = new Store();
            AssetId debris = store.Add(EffectPresets.Debris(), "FX_Debris");
            var parent = new EffectAsset();
            for (int i = 0; i < EffectPartAnalyzer.MaxChannels + 1; i++)
            {
                parent.References.Add(Reference(debris, $"R{i}", default));
            }
            EffectCompileResult result = Compile(parent, store);
            Assert.Contains(result.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("Channel が合計"));
        }

        // ---- 乱数の安定 ----

        [Fact]
        public void SeedSalt_DependsOnTheReferenceId_NotOnOrder()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var parent = new EffectAsset();
            EffectReference a = Reference(smoke, "A", default);
            EffectReference b = Reference(smoke, "B", default);
            parent.References.Add(a);
            parent.References.Add(b);
            Dictionary<Guid, uint> first = Compile(parent, store).Parts.ToDictionary(p => p.Placement!.Reference.Id, p => p.Placement!.SeedSalt);

            parent.References.Reverse();
            parent.References.Insert(0, Reference(smoke, "C", default));
            Dictionary<Guid, uint> second = Compile(parent, store).Parts.ToDictionary(p => p.Placement!.Reference.Id, p => p.Placement!.SeedSalt);
            Assert.Equal(first[a.Id], second[a.Id]);
            Assert.Equal(first[b.Id], second[b.Id]);
        }

        // ---- Input の結び付け ----

        [Fact]
        public void ParentInputBinding_ProducesACopy_AndChecksTheType()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var parent = new EffectAsset();
            parent.Inputs.Add(new EffectInput { Name = "Color", Type = EffectValueType.Float4, Default = new Vector4(0.2f, 0.4f, 0.6f, 1f) });
            parent.Inputs.Add(new EffectInput { Name = "Scalar", Type = EffectValueType.Float, Default = new Vector4(0.5f, 0f, 0f, 0f) });
            EffectReference reference = Reference(smoke, "A", default);
            reference.Inputs.Add(new EffectReferenceInput { Name = "Tint", Source = EffectReferenceInputSource.Input, Input = "Color" });
            parent.References.Add(reference);

            EffectCompileResult result = Compile(parent, store);
            AssertNoErrors(result);
            EffectPartCompileResult part = result.Parts.Single();
            uint destination = part.Placement!.InputBase + (uint)part.Plan.Inputs.First(i => i.Input.Name == "Tint").Offset;
            EffectInputCopy copy = Assert.Single(result.InputCopies);
            Assert.Equal((uint)result.Inputs.First(i => i.Input.Name == "Color").Offset, copy.Source);
            Assert.Equal(destination, copy.Destination);
            Assert.Equal(new Vector4(0.2f, 0.4f, 0.6f, 1f), ReadSlot(result.InputInitial, destination)); // 初期値も親の既定値

            reference.Inputs[0].Input = "Scalar"; // float → float4 は結べない
            Assert.Contains(Compile(parent, store).Diagnostics,
                d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("結び付けられません"));
            reference.Inputs[0].Input = "Missing";
            Assert.Contains(Compile(parent, store).Diagnostics,
                d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("'Missing'"));
        }

        // ---- 拒否 ----

        [Fact]
        public void NestedReference_SelfReference_MissingTarget_AndMissingResolver_AreErrors()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var middle = new EffectAsset();
            middle.References.Add(Reference(smoke, "Inner", default));
            AssetId middleId = store.Add(middle, "FX_Middle");

            var parent = new EffectAsset();
            parent.References.Add(Reference(middleId, "Outer", default));
            Assert.Contains(Compile(parent, store).Diagnostics, d => d.Code == "ZFX0010" && d.Message.Contains("1 段"));

            AssetId self = AssetId.New();
            var selfie = new EffectAsset();
            selfie.References.Add(Reference(self, "Me", default));
            Assert.Contains(Compile(selfie, store, self: self).Diagnostics, d => d.Code == "ZFX0010" && d.Message.Contains("自分自身"));

            var dangling = new EffectAsset();
            dangling.References.Add(Reference(AssetId.New(), "Gone", default));
            Assert.Contains(Compile(dangling, store).Diagnostics,
                d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("見つかりません"));

            var noResolver = new EffectAsset();
            noResolver.References.Add(Reference(smoke, "A", default));
            EffectCompileResult result = new EffectCompiler(Library).Compile(noResolver, "X", new EffectCompileOptions { CompileShaders = false });
            Assert.True(result.HasErrors);
        }

        // ---- bounds ----

        [Fact]
        public void Bounds_AreTheUnionOfParentAndPlacedReferences()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke"); // bounds (-3,-1,-3)..(3,4,3)
            var parent = new EffectAsset { BoundsMin = new Vector3(-1f, -1f, -1f), BoundsMax = new Vector3(1f, 1f, 1f) };
            EffectReference reference = Reference(smoke, "A", new Vector3(10f, 0f, 0f));
            reference.Scale = 2f;
            parent.References.Add(reference);
            EffectCompileResult result = Compile(parent, store);
            AssertNoErrors(result);
            Assert.Equal(new Vector3(-1f, -2f, -6f), result.BoundsMin);
            Assert.Equal(new Vector3(16f, 8f, 6f), result.BoundsMax);
        }

        // ---- テキスト / ドキュメント ----

        [Fact]
        public void Toml_RoundTripsReferences()
        {
            var parent = new EffectAsset();
            EffectReference reference = Reference(AssetId.New(), "SmokeA", new Vector3(1f, 2f, 3f), new Vector4(1f, 0.5f, 0.25f, 1f));
            reference.Rotation = new Vector3(0f, 90f, 0f);
            reference.Scale = 1.5f;
            reference.Inputs.Add(new EffectReferenceInput { Name = "Strength", Source = EffectReferenceInputSource.Input, Input = "Power" });
            parent.References.Add(reference);

            string text = EffectToml.Write(parent, Library);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            EffectReference back = Assert.Single(read!.References);
            Assert.Equal(reference.Id, back.Id);
            Assert.Equal(reference.Effect, back.Effect);
            Assert.Equal(reference.Position, back.Position);
            Assert.Equal(reference.Rotation, back.Rotation);
            Assert.Equal(1.5f, back.Scale);
            Assert.Equal(EffectReferenceInputSource.Input, back.Inputs.Single(i => i.Name == "Strength").Source);
            Assert.Equal(text, EffectToml.Write(read, Library));
        }

        [Fact]
        public void Document_AddEditRemoveReference_IsUndoable()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            var document = new EffectDocument(new EffectAsset(), Library) { ReferenceResolver = store.Resolve };
            var edits = new List<EffectEdit>();
            document.EditCommitted += edits.Add;

            EffectReference a = document.AddReference(smoke, "Smoke");
            EffectReference b = document.AddReference(smoke, "Smoke");
            Assert.Equal("Smoke2", b.Name);
            document.EditReference(a.Id, r => r.Position = new Vector3(1f, 0f, 0f));
            document.EditReferenceInput(a.Id, "Tint", i => i.Value = new Vector4(1f, 0f, 0f, 1f));
            Assert.Equal(4, edits.Count);
            Assert.False(document.AnalyzeResult("Parent").HasErrors, string.Join("\n", document.Analyze("Parent")));

            document.Restore(edits[^1].Before);
            Assert.Empty(document.Asset.References[0].Inputs);
            document.RemoveReference(b.Id);
            Assert.Single(document.Asset.References);
        }

        [Fact]
        public void Detach_CopiesPartsAndResolvesInputsAndChannels()
        {
            var store = new Store();
            AssetId smoke = store.Add(TintedSmoke(), "FX_Smoke");
            AssetId debris = store.Add(EffectPresets.Debris(), "FX_Debris");
            var document = new EffectDocument(new EffectAsset(), Library) { ReferenceResolver = store.Resolve };
            EffectReference red = document.AddReference(smoke, "Red");
            document.EditReferenceInput(red.Id, "Tint", i => i.Value = new Vector4(1f, 0f, 0f, 1f));
            EffectReference hits = document.AddReference(debris, "Hits");

            Assert.True(document.DetachReference(red.Id, out string? reason), reason);
            EffectPart copied = Assert.Single(document.Asset.Parts);
            Assert.Equal("Red Smoke", copied.Name);
            EffectParamValue color = copied.Behavior.First(m => m.Module == "Zen.InitialColor").Params.Single();
            Assert.Equal(EffectParamSource.Constant, color.Source); // 参照先の Input は結び付けの値(定数)へ
            Assert.Equal(new Vector4(1f, 0f, 0f, 1f), color.Value);

            Assert.True(document.DetachReference(hits.Id, out reason), reason);
            Assert.Empty(document.Asset.References);
            Assert.Contains(document.Asset.Channels, c => c.Name == "HitsImpacts");
            Assert.All(document.Asset.Parts.SelectMany(p => p.Spawn).Where(s => s.Kind == EffectSpawnerKind.FromChannel),
                s => Assert.Equal("HitsImpacts", s.Channel));
            Assert.False(document.AnalyzeResult("Parent").HasErrors, string.Join("\n", document.Analyze("Parent")));

            // 配置のある参照は切り離せない(Part は配置を持たない)。
            EffectReference placed = document.AddReference(smoke, "Placed");
            document.EditReference(placed.Id, r => r.Position = new Vector3(1f, 0f, 0f));
            Assert.False(document.DetachReference(placed.Id, out reason));
            Assert.NotNull(reason);
        }
    }
}
