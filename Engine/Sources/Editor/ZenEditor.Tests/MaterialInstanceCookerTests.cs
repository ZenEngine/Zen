using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material;
using ZenEditor.Material.Cook;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// MaterialInstanceCooker: **根の Guid + 上書きだけ**の product(型 ID は根と同じ 'Zen.Material'・instanceRoot が有効)を書く
    /// (Docs/Design/MaterialInstance.md)。シェーダはコンパイルせず、根の表・シェーダ・既定ブロックはランタイムが根から共有する。
    ///
    /// このテストが固定する不変条件:
    ///  - product にシェーダの chunk もパラメータブロックも無い(CAS も増えない)。根は Hard import(Include かつ Reference)
    ///  - override のキーは Guid だけ。親側でリネームしても解決は変わらない(名前修復パスが存在しない)
    ///  - 根に無い Guid・種別の違う override は黙って別パラメータへ吸わせず、警告して落とす
    ///  - テクスチャ: 行がある = 上書き(無効 Guid = 明示的な解除)、行が無い = 継承
    /// 検証は「期待する上書きを生成 writer で組んだ payload」とのバイト一致(product の配置をテストに手書きしない)。
    /// </summary>
    public sealed class MaterialInstanceCookerTests : IDisposable
    {
        // 専用ディレクトリに隔離(CAS = cooked 隣接の cas/ を汚さない)。
        private readonly string _dir = Directory.CreateDirectory(
            Path.Combine(Path.GetTempPath(), "ZenMatInst_" + Guid.NewGuid().ToString("N"))).FullName;
        private readonly string _parentPath;
        private readonly string _instancePath;
        private readonly string _midPath;
        private readonly string _parentCooked;
        private readonly string _instanceCooked;

        public MaterialInstanceCookerTests()
        {
            _parentPath = Path.Combine(_dir, "parent.znasset");
            _instancePath = Path.Combine(_dir, "instance.znasset");
            _midPath = Path.Combine(_dir, "mid.znasset");
            _parentCooked = Path.Combine(_dir, "parentcooked.znasset");
            _instanceCooked = Path.Combine(_dir, "instancecooked.znasset");
        }

        private readonly Guid _roughnessId = Guid.NewGuid();
        private readonly Guid _tintId = Guid.NewGuid();
        private readonly Guid _textureId = Guid.NewGuid();
        private readonly Guid _vectorId = Guid.NewGuid();

        [Fact]
        public void Cook_Instance_WritesNoShadersNoBlockAndImportsTheRoot()
        {
            // 根を焼いて CAS に DXIL を置いた後、インスタンスを焼いても CAS は増えず、product は bulk を持たない。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            CookParent(parentId);
            string casDir = Path.Combine(_dir, AssetCas.DirectoryName);
            string[] afterParent = Directory.GetFiles(casDir);
            Assert.NotEmpty(afterParent);

            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _roughnessId,
                ParameterName = "Roughness",
                Value = 0.9f,
            });
            CookInstance(instance, parentId);

            Assert.Equal(afterParent, Directory.GetFiles(casDir)); // DXIL を焼かない
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Empty(header.BulkChunks); // シェーダもパラメータブロックも持たない
            Assert.Equal(AssetTypeId.Hash("Zen.Material"), header.AssetTypeId);
            AssetImport root = Assert.Single(header.Imports, i => i.Id == parentId);
            Assert.Equal(AssetRefKind.Hard, root.Kind);
        }

        [Fact]
        public void Cook_Instance_RequestsNoShaders()
        {
            // インスタンスの cook はシェーダを一切要求しない(キャッシュ命中も数える = 根を先に焼いて温めても見逃さない)。
            // 対照として根の cook は要求する(数える仕組みが効いている)。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _roughnessId, Value = 0.9f });

            Func<long> requests = MaterialCooker.CountShaderRequestsInThisFlow();
            CookInstance(instance, parentId);
            Assert.Equal(0, requests());
            CookParent(parentId);
            Assert.True(requests() > 0, "the counter does not see the root's shader requests");
        }

        [Fact]
        public void Cook_ScalarOverride_WritesOnlyTheOverrideKeyedById()
        {
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _roughnessId,
                ParameterName = "Roughness", // 非権威(解決には使わない)
                Value = 0.9f,
            });
            AssetCookResult result = CookInstance(instance, parentId);

            AssertProduct(parentId, values: new[] { Scalar(_roughnessId, 0.9f) });
            Assert.Empty(result.Warnings);
        }

        [Fact]
        public void Cook_ParentRename_DoesNotBreakOverride()
        {
            // 親のパラメータを **リネームしてから** cook しても、override は Guid で繋がったまま。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, roughnessName: "SurfaceRoughness");
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _roughnessId,
                ParameterName = "Roughness", // 保存時点の古い名前(親はもう SurfaceRoughness)
                Value = 0.9f,
            });
            AssetCookResult result = CookInstance(instance, parentId);

            AssertProduct(parentId, values: new[] { Scalar(_roughnessId, 0.9f) });
            Assert.DoesNotContain(result.Warnings, w => w.Contains("ありません")); // 孤立扱いされない
        }

        [Fact]
        public void Cook_OrphanedOverride_WarnsAndIsDropped()
        {
            // 親に存在しない Guid = パラメータが削除された/作り直された。名前で拾い直すと別物へ誤接続するので、落として警告する。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = Guid.NewGuid(), // 親に無い
                ParameterName = "Roughness",  // 名前は親に「ある」が、解決には使われない
                Value = 0.9f,
            });
            AssetCookResult result = CookInstance(instance, parentId);

            Assert.True(result.Success);
            Assert.Contains(result.Warnings, w => w.Contains("ありません"));
            AssertProduct(parentId); // 上書きなし(同名の親パラメータへ吸われていない)
        }

        [Fact]
        public void Cook_TextureOverride_WritesTheRowAndImportsTheTexture()
        {
            var parentTexture = new AssetId(0x1111111111111111UL, 0x2222222222222222UL);
            var overrideTexture = new AssetId(0x3333333333333333UL, 0x4444444444444444UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, texture: parentTexture,
                samplerOverride: TextureSamplerOverride.Mirror);

            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.TextureOverrides.Add(new MaterialTextureOverride
            {
                ParameterId = _textureId,
                Texture = (HardAssetId<Texture2DAsset>)overrideTexture,
            });
            CookInstance(instance, parentId);

            AssertProduct(parentId, textures: new[] { TextureRow(_textureId, overrideTexture) });
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            // 上書き先は Hard import(ランタイムの自動ロード対象)。根のテクスチャは根の閉包が運ぶので MI には載らない。
            Assert.Contains(header.Imports, i => i.Id == overrideTexture && i.Kind == AssetRefKind.Hard);
            Assert.DoesNotContain(header.Imports, i => i.Id == parentTexture);
        }

        [Fact]
        public void Cook_TextureCleared_WritesAnExplicitEmptyRow()
        {
            // 明示的な解除(無効 Guid の上書き)は「上書きなし = 継承」と区別して行を書く。無効 Guid は import しない。
            var parentTexture = new AssetId(0x1111111111111111UL, 0x2222222222222222UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, texture: parentTexture);
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.TextureOverrides.Add(new MaterialTextureOverride { ParameterId = _textureId, Texture = default });
            CookInstance(instance, parentId);

            AssertProduct(parentId, textures: new[] { TextureRow(_textureId, default) });
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Equal(new[] { parentId }, header.Imports.Select(i => i.Id).ToArray());
        }

        // ===== サブサーフェスのプロファイルの上書き(Docs/Design/SubsurfaceScattering.md §8.1) =====

        [Fact]
        public void Cook_SubsurfaceProfileOverride_WritesTheReferenceAndImportsIt()
        {
            // 根が Shading Model = SubsurfaceProfile(枠番号の欄を持つ)なら、インスタンスのプロファイルの上書きが product に載り、
            // プロファイルは Hard import になる(ランタイムの汎用ローダが先にロードする)。
            var profile = new AssetId(0x5555555555555555UL, 0x6666666666666666UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, shadingModel: MaterialShadingModel.SubsurfaceProfile);
            var instance = new MaterialInstanceAsset
            {
                Parent = parentId,
                SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(profile),
            };
            AssetCookResult result = CookInstance(instance, parentId);
            Assert.Empty(result.Warnings);

            AssertProduct(parentId, subsurfaceProfile: profile);
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Contains(header.Imports, i => i.Id == profile && i.Kind == AssetRefKind.Hard);
        }

        [Fact]
        public void Cook_NoSubsurfaceProfileOverride_InheritsTheRoot()
        {
            // 上書きが無い(無効な参照)= 根の指定のまま。product には何も載らず、import も増えない。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, shadingModel: MaterialShadingModel.SubsurfaceProfile);
            CookInstance(new MaterialInstanceAsset { Parent = parentId }, parentId);
            AssertProduct(parentId);
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Equal(new[] { parentId }, header.Imports.Select(i => i.Id).ToArray());
        }

        [Theory]
        [InlineData(MaterialShadingModel.Default)]
        [InlineData(MaterialShadingModel.Subsurface)]
        public void Cook_SubsurfaceProfileOverride_OnParentWithoutTheSlot_WarnsAndIsDropped(MaterialShadingModel parentModel)
        {
            // 根が枠番号の欄を持たない(Default や、プロファイル無しの Subsurface)なら、上書きはランタイムが書く場所が無い。
            // 黙って無視せず、警告して落とす(product にも import にも載せない)。
            var profile = new AssetId(0x5555555555555555UL, 0x6666666666666666UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, shadingModel: parentModel);
            var instance = new MaterialInstanceAsset
            {
                Parent = parentId,
                SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(profile),
            };
            AssetCookResult result = CookInstance(instance, parentId);
            Assert.Single(result.Warnings);

            AssertProduct(parentId);
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.DoesNotContain(header.Imports, i => i.Id == profile);
        }

        [Fact]
        public void MergeOverrides_SubsurfaceProfile_LeafWinsAndUnsetInherits()
        {
            var a = new AssetId(0xAAAAUL, 0x1UL);
            var b = new AssetId(0xBBBBUL, 0x2UL);
            var mid = new MaterialInstanceAsset { SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(a) };
            var leafUnset = new MaterialInstanceAsset();
            var leafSet = new MaterialInstanceAsset { SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(b) };

            // チェーンは根に近い順。葉が未指定なら祖先の指定を引き継ぎ、葉が指定すれば葉が勝つ。
            Assert.Equal(a, MaterialInstanceChain.MergeOverrides(new[] { mid, leafUnset }).SubsurfaceProfile);
            Assert.Equal(b, MaterialInstanceChain.MergeOverrides(new[] { mid, leafSet }).SubsurfaceProfile);
            Assert.False(MaterialInstanceChain.MergeOverrides(new[] { leafUnset }).SubsurfaceProfile.IsValid);
        }

        [Fact]
        public void Cook_VectorOverride_WritesAllComponents()
        {
            AssetId parentId = WriteParent(
                roughness: 0.25f, tint: 0.5f,
                vector: new ZenEditor.Mathematics.LinearColor(0.1f, 0.2f, 0.3f, 0.4f));
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.VectorOverrides.Add(new MaterialVectorOverride
            {
                ParameterId = _vectorId,
                ParameterName = "TintColor",
                Value = new ZenEditor.Mathematics.LinearColor(0.9f, 0.8f, 0.7f, 0.6f),
            });
            AssetCookResult result = CookInstance(instance, parentId);

            AssertProduct(parentId, values: new[]
            {
                new ZenEditor.Generated.Cpp.MaterialProductValueOverrideData
                {
                    ParameterId = ToAssetId(_vectorId), ComponentCount = 4, X = 0.9f, Y = 0.8f, Z = 0.7f, W = 0.6f,
                },
            });
            Assert.DoesNotContain(result.Warnings, w => w.Contains("無視しました"));
        }

        [Fact]
        public void Cook_KindMismatchedOverride_WarnsAndIsDropped()
        {
            // Guid は一致するが種別が違う(パラメータが別種で作り直され Guid が再利用されたケース)。
            AssetId parentId = WriteParent(
                roughness: 0.25f, tint: 0.5f,
                vector: new ZenEditor.Mathematics.LinearColor(0.1f, 0.2f, 0.3f, 0.4f));
            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _vectorId, ParameterName = "TintColor", Value = 0.99f, // ベクタへスカラ
            });
            instance.VectorOverrides.Add(new MaterialVectorOverride
            {
                ParameterId = _roughnessId, ParameterName = "Roughness",             // スカラへベクタ
                Value = new ZenEditor.Mathematics.LinearColor(0.9f, 0.9f, 0.9f, 0.9f),
            });
            AssetCookResult result = CookInstance(instance, parentId);

            Assert.True(result.Success);
            Assert.Equal(2, result.Warnings.Count(w => w.Contains("種別が一致しません")));
            AssertProduct(parentId); // どちらも落ちる
        }

        [Fact]
        public void Cook_ViaDriver_RootIsAReferenceButItsTexturesAreNot()
        {
            // 根は Include かつ Reference(内容のレイアウトを読み、ランタイムは根に結び付く)= product の Hard import と導出依存に載る。
            // 根のテクスチャは根の閉包が運ぶので、インスタンスの product には載らない(封筒の合流が source の行を漏らさない)。
            var parentTexture = new AssetId(0x1111111111111111UL, 0x2222222222222222UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, texture: parentTexture);

            AssetTypeRegistry types = BuildRegistry();
            var instance = new MaterialInstanceAsset { Parent = parentId };
            File.WriteAllBytes(
                _instancePath, new AssetSerializer(types).Write(instance, AssetId.New(), editorMetadata: null));
            Assert.True(AssetFile.TryReadHeader(_instancePath, out AssetFileHeader sourceHeader));
            Assert.Contains(sourceHeader.Imports, i => i.Id == parentId);

            AssetCookResult result = AssetCookDriver.Cook(new MaterialInstanceCooker(types), new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                DependencyPathResolver = id => id == parentId ? _parentPath : null,
            });
            Assert.True(result.Success, string.Join("; ", result.Errors));

            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Contains(header.Imports, i => i.Id == parentId && i.Kind == AssetRefKind.Hard);
            Assert.DoesNotContain(header.Imports, i => i.Id == parentTexture);
            Assert.Contains(parentId, result.Dependencies);
        }

        [Fact]
        public void Cook_NestedChain_LeafWins_AndReferencesOnlyTheRoot()
        {
            // material ← A(roughness/tint を override)← B(tint だけ override)。
            // 期待: tint = B(leaf が勝つ)、roughness = A(祖先の override が生き残る)、根 = material(中間の A ではない)、
            //       祖先 2 つが source 依存に載る(どちらを編集しても再 cook)、ランタイムの参照は根だけ。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);

            AssetTypeRegistry types = BuildRegistry();
            AssetId midId = AssetId.New();
            var mid = new MaterialInstanceAsset { Parent = parentId };
            mid.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _roughnessId, Value = 0.4f });
            mid.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _tintId, Value = 0.7f });
            File.WriteAllBytes(_midPath, new AssetSerializer(types).Write(mid, midId, editorMetadata: null));

            var leaf = new MaterialInstanceAsset { Parent = midId };
            leaf.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _tintId, Value = 0.9f });
            File.WriteAllBytes(
                _instancePath, new AssetSerializer(types).Write(leaf, AssetId.New(), editorMetadata: null));

            var context = new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                DependencyPathResolver = id =>
                    id == parentId ? _parentPath : id == midId ? _midPath : null,
            };
            AssetCookResult result = new MaterialInstanceCooker(types).Cook(context);
            Assert.True(result.Success, string.Join("; ", result.Errors));

            AssertProduct(parentId, values: new[] { Scalar(_roughnessId, 0.4f), Scalar(_tintId, 0.9f) });
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.DoesNotContain(header.Imports, i => i.Id == midId); // 中間は Include のみ(内容を畳む)

            Assert.Contains(context.SourceDependencies, d => PathEquals(d.Path, _parentPath));
            Assert.Contains(context.SourceDependencies, d => PathEquals(d.Path, _midPath));
        }

        [Fact]
        public void Cook_CyclicChain_Fails()
        {
            // A.Parent = B / B.Parent = A。遡上は visited 集合で止まり、明確なエラーで失敗する。
            AssetTypeRegistry types = BuildRegistry();
            AssetId aId = AssetId.New();
            AssetId bId = AssetId.New();
            File.WriteAllBytes(_instancePath, new AssetSerializer(types)
                .Write(new MaterialInstanceAsset { Parent = bId }, aId, editorMetadata: null));
            File.WriteAllBytes(_midPath, new AssetSerializer(types)
                .Write(new MaterialInstanceAsset { Parent = aId }, bId, editorMetadata: null));

            AssetCookResult result = new MaterialInstanceCooker(types).Cook(new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                DependencyPathResolver = id => id == aId ? _instancePath : id == bId ? _midPath : null,
            });

            Assert.False(result.Success);
            Assert.Contains(result.Errors, e => e.Contains("循環"));
        }

        [Fact]
        public void Cook_ParentIsNotMaterialType_Fails()
        {
            // 親が Material 系ではないアセットを指している(ピッカーのフィルタをすり抜けた/手で書き換えられた)。
            AssetTypeRegistry types = BuildRegistry();
            AssetId textureId = AssetId.New();
            File.WriteAllBytes(_midPath, new AssetSerializer(types)
                .Write(new Texture2DAsset(), textureId, editorMetadata: null));
            File.WriteAllBytes(_instancePath, new AssetSerializer(types)
                .Write(new MaterialInstanceAsset { Parent = textureId }, AssetId.New(), editorMetadata: null));

            AssetCookResult result = new MaterialInstanceCooker(types).Cook(new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                DependencyPathResolver = id => id == textureId ? _midPath : null,
            });

            Assert.False(result.Success);
            Assert.Contains(result.Errors, e => e.Contains("ではありません"));
        }

        private static bool PathEquals(string a, string b) =>
            string.Equals(Path.GetFullPath(a), Path.GetFullPath(b), StringComparison.OrdinalIgnoreCase);

        [Fact]
        public void Cook_WithoutParent_Fails()
        {
            var instance = new MaterialInstanceAsset();
            AssetCookResult result = CookInstance(instance, AssetId.Empty, expectSuccess: false);

            Assert.False(result.Success);
            Assert.Contains(result.Errors, e => e.Contains("親マテリアル"));
        }

        // ===== ヘルパ =====

        private static AssetTypeRegistry BuildRegistry()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(MaterialInstanceAsset), DisplayName = "Material Instance",
            });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            return types;
        }

        private AssetId WriteParent(
            float roughness, float tint, string roughnessName = "Roughness", AssetId? texture = null,
            ZenEditor.Mathematics.LinearColor? vector = null,
            TextureSamplerOverride samplerOverride = TextureSamplerOverride.Inherit,
            MaterialShadingModel shadingModel = MaterialShadingModel.Default)
        {
            var graph = new MaterialGraph();
            graph.Output.ShadingModel = shadingModel;
            var rough = new ScalarParameterNode
            {
                ParameterId = _roughnessId, ParameterName = roughnessName, Value = roughness,
            };
            var tintNode = new ScalarParameterNode
            {
                ParameterId = _tintId, ParameterName = "Tint", Value = tint,
            };
            graph.Add(rough);
            graph.Add(tintNode);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);
            graph.Connect(tintNode.Outputs[0], graph.Output.Metallic);

            if (texture is { } textureId)
            {
                var sample = new TextureSampleNode
                {
                    ParameterId = _textureId,
                    ParameterName = "Albedo",
                    Texture = (HardAssetId<Texture2DAsset>)textureId,
                    SamplerOverride = samplerOverride,
                };
                graph.Add(sample);
                graph.Connect(sample.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);
            }

            if (vector is { } vectorValue)
            {
                var vectorNode = new VectorParameterNode
                {
                    ParameterId = _vectorId, ParameterName = "TintColor", Value = vectorValue,
                };
                graph.Add(vectorNode);
                graph.Connect(vectorNode.Outputs.Single(o => o.Name == "RGB"), graph.Output.Emissive);
            }

            var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };
            AssetId id = AssetId.New();
            File.WriteAllBytes(_parentPath, new AssetSerializer(BuildRegistry()).Write(asset, id, editorMetadata: null));
            return id;
        }

        private void CookParent(AssetId parentId)
        {
            AssetTypeRegistry types = BuildRegistry();
            AssetCookResult result = new MaterialCooker(types).Cook(new AssetCookContext
            {
                AssetFilePath = _parentPath,
                OutputPath = _parentCooked,
            });
            Assert.True(result.Success, string.Join("; ", result.Errors));
        }

        private AssetCookResult CookInstance(
            MaterialInstanceAsset instance, AssetId parentId, bool expectSuccess = true)
        {
            AssetTypeRegistry types = BuildRegistry();
            File.WriteAllBytes(
                _instancePath, new AssetSerializer(types).Write(instance, AssetId.New(), editorMetadata: null));

            AssetCookResult result = new MaterialInstanceCooker(types).Cook(new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                // ドライバが注入する解決器。インスタンスは親の**ソース**を読む(cook 順に依存しない)。
                DependencyPathResolver = id => id == parentId ? _parentPath : null,
            });
            if (expectSuccess)
            {
                Assert.True(result.Success, string.Join("; ", result.Errors));
            }
            return result;
        }

        /// <summary>
        /// cook した product の payload が「期待する上書きを生成 writer で組んだもの」とバイト単位で一致するか
        /// (値の上書きの並び = スカラ → ベクタの順。テクスチャは上書きの順)。
        /// </summary>
        private void AssertProduct(
            AssetId root,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData>? values = null,
            IEnumerable<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData>? textures = null,
            AssetId subsurfaceProfile = default)
        {
            var expected = new ZenEditor.Generated.Cpp.MaterialProductWriter { InstanceRoot = root, SubsurfaceProfile = subsurfaceProfile };
            expected.ValueOverrides.AddRange(values ?? Enumerable.Empty<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData>());
            expected.TextureOverrides.AddRange(textures ?? Enumerable.Empty<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData>());
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.Equal(Convert.ToHexString(expected.Build()), Convert.ToHexString(AssetFile.ReadPayload(_instanceCooked, header)));
        }

        private static ZenEditor.Generated.Cpp.MaterialProductValueOverrideData Scalar(Guid id, float value) =>
            new() { ParameterId = ToAssetId(id), ComponentCount = 1, X = value };

        private static ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData TextureRow(Guid id, AssetId texture) =>
            new() { ParameterId = ToAssetId(id), Texture = texture };

        // C# Guid → native zen::Guid(u64 Low + u64 High、LE)。cooker の MaterialBake.ToAssetId と同じ。
        private static AssetId ToAssetId(Guid id)
        {
            Span<byte> bytes = stackalloc byte[16];
            Assert.True(id.TryWriteBytes(bytes));
            return new AssetId(BitConverter.ToUInt64(bytes[..8]), BitConverter.ToUInt64(bytes[8..]));
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }
    }
}
