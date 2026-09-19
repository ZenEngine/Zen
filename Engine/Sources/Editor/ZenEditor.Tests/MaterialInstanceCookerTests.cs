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
    /// MaterialInstanceCooker: 親のグラフを親と同じ工程で焼き、パラメータ値だけ override して
    /// **親と同じ 'MATL' product** として書き出す(自己完結 = ランタイムは親子を区別しない)。
    ///
    /// このテストが固定する不変条件:
    ///  - override のキーは Guid だけ。親側でリネームしても解決は変わらない(名前修復パスが存在しない)
    ///  - sourceHash が親と一致 = PSO が親と共有される
    ///  - 親に無い Guid の override は黙って別パラメータへ吸わせず、警告して無視する
    /// </summary>
    public sealed class MaterialInstanceCookerTests : IDisposable
    {
        // 専用ディレクトリに隔離(CAS = cooked 隣接の cas/ を汚さない/親子の DXIL 共有を検証できる)。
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
        public void Cook_Instance_SharesParentDxilInCas()
        {
            // 大規模対応の核: インスタンスの product は自己完結のまま、DXIL は CAS(内容アドレス)で
            // 親と**ディスク 1 部を共有**する。インスタンスを何個焼いても cas は 1 バイトも増えない。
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

            Assert.Equal(afterParent, Directory.GetFiles(casDir)); // DXIL の追加コピーはゼロ
            ReadProduct(_parentCooked, out AssetFileHeader parentHeader);
            ReadProduct(_instanceCooked, out AssetFileHeader instanceHeader);
            // 両 product の PS チャンク(行 1)は同一 blob(=同一ハッシュ)を参照する。
            Assert.Equal(BulkChunkKind.ContentHash, parentHeader.BulkChunks[1].Kind);
            Assert.Equal(
                AssetCas.FileNameOf(parentHeader.BulkChunks[1].Hash),
                AssetCas.FileNameOf(instanceHeader.BulkChunks[1].Hash));
            // paramBlock(行 0)はインラインのまま(インスタンス固有の値が入る)。
            Assert.Equal(BulkChunkKind.InlineOffset, instanceHeader.BulkChunks[0].Kind);
        }

        [Fact]
        public void Cook_ScalarOverride_ReplacesValueAndKeepsParentSourceHash()
        {
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            CookParent(parentId);
            Product parentProduct = ReadProduct(_parentCooked, out AssetFileHeader parentHeader);
            byte[] parentBlock = ReadBulk(_parentCooked, parentHeader, (int)parentProduct.ParamBlockChunk);

            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _roughnessId,
                ParameterName = "Roughness", // 非権威(解決には使わない)
                Value = 0.9f,
            });
            CookInstance(instance, parentId);

            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);

            // PSO 共有キーが親と同一 = 同じ PSO に乗る。
            Assert.Equal(parentProduct.SourceHash, product.SourceHash);
            // bulk は親と同じ 3 本(paramBlock / PS / resolve PS)= 自己完結。
            Assert.Equal(3, header.BulkChunks.Count);

            // 上書きしたパラメータだけ値が変わり、他は親の既定のまま。
            uint roughOffset = product.Parameters.Single(p => p.Id == _roughnessId).Offset;
            uint tintOffset = product.Parameters.Single(p => p.Id == _tintId).Offset;
            Assert.Equal(0.9f, BitConverter.ToSingle(block, (int)roughOffset), 5);
            Assert.Equal(0.5f, BitConverter.ToSingle(block, (int)tintOffset), 5);
            Assert.Equal(0.25f, BitConverter.ToSingle(parentBlock, (int)roughOffset), 5); // 親は無傷
        }

        [Fact]
        public void Cook_ParentRename_DoesNotBreakOverride()
        {
            // 親のパラメータを **リネームしてから** cook しても、override は Guid で繋がったまま。
            // これが名前キー方式との決定的な差(名前キーなら修復パスが無いと override が外れる)。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, roughnessName: "SurfaceRoughness");

            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = _roughnessId,
                ParameterName = "Roughness", // 保存時点の古い名前(親はもう SurfaceRoughness)
                Value = 0.9f,
            });
            AssetCookResult result = CookInstance(instance, parentId);

            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);

            MaterialInstanceCookerTests.Entry entry = product.Parameters.Single(p => p.Id == _roughnessId);
            Assert.Equal("SurfaceRoughness", entry.Name);                       // 表示名は親の現在値
            Assert.Equal(0.9f, BitConverter.ToSingle(block, (int)entry.Offset), 5); // override は効いている
            Assert.DoesNotContain(result.Warnings, w => w.Contains("ありません"));  // 孤立扱いされない
        }

        [Fact]
        public void Cook_OrphanedOverride_WarnsAndIsIgnored()
        {
            // 親に存在しない Guid = パラメータが削除された/作り直された。名前で拾い直すと別物へ
            // 誤接続するので、繋がずに警告する。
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

            // 同名の親パラメータへ吸われていないこと(既定値のまま)。
            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);
            uint offset = product.Parameters.Single(p => p.Id == _roughnessId).Offset;
            Assert.Equal(0.25f, BitConverter.ToSingle(block, (int)offset), 5);
        }

        [Fact]
        public void Cook_TextureOverride_ReplacesReferenceAndImport()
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

            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);

            // 参照先が差し替わり、ImportMap も差し替え後を指す(ランタイムの自動ロード対象)。
            Assert.Equal(overrideTexture.Low, Assert.Single(product.Textures).GuidLow);
            // サンプラ override は親の値をそのまま引き継ぐ(インスタンスは Guid 差し替えのみ)。3=Mirror。
            Assert.Equal((byte)TextureSamplerOverride.Mirror, Assert.Single(product.Textures).AddressOverride);
            Assert.Contains(header.Imports, i => i.Id == overrideTexture);
            Assert.DoesNotContain(header.Imports, i => i.Id == parentTexture);
        }

        [Fact]
        public void Cook_VectorOverride_WritesAllComponents()
        {
            AssetId parentId = WriteParent(
                roughness: 0.25f, tint: 0.5f,
                vector: new ZenEditor.Mathematics.LinearColor(0.1f, 0.2f, 0.3f, 0.4f));
            CookParent(parentId);
            Product parentProduct = ReadProduct(_parentCooked, out _);

            var instance = new MaterialInstanceAsset { Parent = parentId };
            instance.VectorOverrides.Add(new MaterialVectorOverride
            {
                ParameterId = _vectorId,
                ParameterName = "TintColor",
                Value = new ZenEditor.Mathematics.LinearColor(0.9f, 0.8f, 0.7f, 0.6f),
            });
            AssetCookResult result = CookInstance(instance, parentId);

            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);

            Assert.Equal(parentProduct.SourceHash, product.SourceHash); // PSO 共有は維持
            Entry entry = product.Parameters.Single(p => p.Id == _vectorId);
            Assert.Equal(4u, entry.Components);
            Assert.Equal(0.9f, BitConverter.ToSingle(block, (int)entry.Offset + 0), 5);
            Assert.Equal(0.8f, BitConverter.ToSingle(block, (int)entry.Offset + 4), 5);
            Assert.Equal(0.7f, BitConverter.ToSingle(block, (int)entry.Offset + 8), 5);
            Assert.Equal(0.6f, BitConverter.ToSingle(block, (int)entry.Offset + 12), 5);
            Assert.DoesNotContain(result.Warnings, w => w.Contains("無視しました"));

            // 親の既定値はスカラ側テストと同じく無傷(別 cook 産物)。
            uint roughOffset = product.Parameters.Single(p => p.Id == _roughnessId).Offset;
            Assert.Equal(0.25f, BitConverter.ToSingle(block, (int)roughOffset), 5);
        }

        [Fact]
        public void Cook_KindMismatchedOverride_WarnsAndIsIgnored()
        {
            // Guid は一致するが種別が違う(パラメータが別種で作り直され Guid が再利用されたケース)。
            // スカラ値がベクタの X を黙って潰す/ベクタがスカラ隣接領域へはみ出す、の両方を拒否する。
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

            // どちらのブロック値も既定のまま。
            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);
            Entry vector = product.Parameters.Single(p => p.Id == _vectorId);
            Entry rough = product.Parameters.Single(p => p.Id == _roughnessId);
            Assert.Equal(0.1f, BitConverter.ToSingle(block, (int)vector.Offset), 5);
            Assert.Equal(0.25f, BitConverter.ToSingle(block, (int)rough.Offset), 5);
        }

        [Fact]
        public void Cook_ViaDriver_ParentIsNotMergedIntoProductImports()
        {
            // 親は Include 依存(内容を焼き込む)であって Reference 依存(ランタイム閉包)ではない。
            // source の ImportMap には Visitor の機械生成で親が Hard として載るが、ドライバの
            // 封筒合流は OpenDependencySource で消費された Id を除外する(cook = Reference 軸への射影)。
            // これが無いと、インスタンスのロードのたびに使いもしない親 product(DXIL+親のテクスチャ閉包)が
            // ランタイムへ推移的にロードされる。
            var parentTexture = new AssetId(0x1111111111111111UL, 0x2222222222222222UL);
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f, texture: parentTexture);

            AssetTypeRegistry types = BuildRegistry();
            var instance = new MaterialInstanceAsset { Parent = parentId };
            File.WriteAllBytes(
                _instancePath, new AssetSerializer(types).Write(instance, AssetId.New(), editorMetadata: null));

            // 前提: source 側には親が Hard で載っている(これ自体は正しい — 削除ガード等が見る)。
            Assert.True(AssetFile.TryReadHeader(_instancePath, out AssetFileHeader sourceHeader));
            Assert.Contains(sourceHeader.Imports, i => i.Id == parentId);

            AssetCookResult result = AssetCookDriver.Cook(new MaterialInstanceCooker(types), new AssetCookContext
            {
                AssetFilePath = _instancePath,
                OutputPath = _instanceCooked,
                DependencyPathResolver = id => id == parentId ? _parentPath : null,
            });
            Assert.True(result.Success, string.Join("; ", result.Errors));

            // product: 親は落ち、テクスチャ(Reference)は残る。導出依存にも親が現れない。
            Assert.True(AssetFile.TryReadHeader(_instanceCooked, out AssetFileHeader header));
            Assert.DoesNotContain(header.Imports, i => i.Id == parentId);
            Assert.Contains(header.Imports, i => i.Id == parentTexture);
            Assert.DoesNotContain(parentId, result.Dependencies);
        }

        [Fact]
        public void Cook_NestedChain_LeafWins()
        {
            // material ← A(roughness/tint を override)← B(tint だけ override)。
            // 期待: tint = B(leaf が勝つ)、roughness = A(祖先の override が生き残る)、
            //       sourceHash = 根と同一(PSO は系統全体で共有)、祖先 2 つが source 依存に載る。
            AssetId parentId = WriteParent(roughness: 0.25f, tint: 0.5f);
            CookParent(parentId);
            Product parentProduct = ReadProduct(_parentCooked, out _);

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

            Product product = ReadProduct(_instanceCooked, out AssetFileHeader header);
            byte[] block = ReadBulk(_instanceCooked, header, (int)product.ParamBlockChunk);
            uint roughOffset = product.Parameters.Single(p => p.Id == _roughnessId).Offset;
            uint tintOffset = product.Parameters.Single(p => p.Id == _tintId).Offset;
            Assert.Equal(0.4f, BitConverter.ToSingle(block, (int)roughOffset), 5); // A の override が残る
            Assert.Equal(0.9f, BitConverter.ToSingle(block, (int)tintOffset), 5);  // leaf が勝つ
            Assert.Equal(parentProduct.SourceHash, product.SourceHash);

            // チェーン全員(根+中間)が source 依存として記録される = どちらを編集しても再 cook。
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
            TextureSamplerOverride samplerOverride = TextureSamplerOverride.Inherit)
        {
            var graph = new MaterialGraph();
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

        // product blob 直読み(root 36B / parameters 要素 32B / textures 要素 56B =
        // 48B + addressOverride u8 @48 + 7B パディング。ZPRB は C++ POD レイアウトそのまま)。
        private sealed class Product
        {
            public string SourceHash = string.Empty;
            public uint ParamBlockChunk;
            public readonly List<Entry> Parameters = new();
            public readonly List<TextureEntry> Textures = new();
        }

        public sealed class Entry
        {
            public Guid Id;
            public string Name = string.Empty;
            public uint Offset;
            public uint Components;
        }

        private sealed class TextureEntry
        {
            public ulong GuidLow;
            public ulong GuidHigh;
            public byte AddressOverride;
        }

        private static Product ReadProduct(string path, out AssetFileHeader header)
        {
            Assert.True(AssetFile.TryReadHeader(path, out header));
            byte[] payload = AssetFile.ReadPayload(path, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'

            const int root = 16;
            var product = new Product
            {
                SourceHash = System.Text.Encoding.UTF8.GetString(
                    payload,
                    (int)BitConverter.ToUInt32(payload, root + 0),
                    (int)BitConverter.ToUInt32(payload, root + 4)),
                ParamBlockChunk = BitConverter.ToUInt32(payload, root + 8),
            };

            uint texOffset = BitConverter.ToUInt32(payload, root + 20);
            uint texCount = BitConverter.ToUInt32(payload, root + 24);
            for (uint i = 0; i < texCount; ++i)
            {
                int element = (int)(texOffset + i * 56);
                product.Textures.Add(new TextureEntry
                {
                    GuidLow = BitConverter.ToUInt64(payload, element + 8),
                    GuidHigh = BitConverter.ToUInt64(payload, element + 16),
                    AddressOverride = payload[element + 48],
                });
            }

            uint paramOffset = BitConverter.ToUInt32(payload, root + 28);
            uint paramCount = BitConverter.ToUInt32(payload, root + 32);
            for (uint i = 0; i < paramCount; ++i)
            {
                int element = (int)(paramOffset + i * 32);
                product.Parameters.Add(new Entry
                {
                    Id = ReadGuid(payload, element),
                    Name = System.Text.Encoding.UTF8.GetString(
                        payload,
                        (int)BitConverter.ToUInt32(payload, element + 16),
                        (int)BitConverter.ToUInt32(payload, element + 20)),
                    Offset = BitConverter.ToUInt32(payload, element + 24),
                    Components = BitConverter.ToUInt32(payload, element + 28),
                });
            }
            return product;
        }

        // native zen::Guid(u64 Low + u64 High、LE)→ C# Guid。cooker の MaterialBake.ToAssetId の逆。
        private static Guid ReadGuid(byte[] payload, int offset) =>
            new(payload.AsSpan(offset, 16));

        private static byte[] ReadBulk(string path, AssetFileHeader header, int chunkIndex) =>
            // インライン/CAS(DXIL は内容アドレス共有ストア)の両方を解決する。
            AssetFile.ReadBulkChunk(path, header.BulkChunks[chunkIndex]);

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }
    }
}
