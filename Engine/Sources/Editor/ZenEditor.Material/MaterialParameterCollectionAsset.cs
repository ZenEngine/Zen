using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Text;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Generated.Cpp;
using ZenEditor.Mathematics;

namespace ZenEditor.Material
{
    /// <summary>コレクションのスカラパラメータ 1 本(名前 + 既定値)。</summary>
    public sealed class CollectionScalarParameter
    {
        /// <summary>永続的な同一性(空なら cook が名前から決定的に採番)。</summary>
        [Browsable(false)]
        [ZnProperty] public Guid ParameterId { get; set; }

        [DisplayName("Name")]
        [ZnProperty] public string Name { get; set; } = "Scalar";

        [DisplayName("Default Value")]
        [ZnProperty] public float DefaultValue { get; set; }
    }

    /// <summary>コレクションのベクトルパラメータ 1 本(名前 + 既定値 XYZW)。</summary>
    public sealed class CollectionVectorParameter
    {
        [Browsable(false)]
        [ZnProperty] public Guid ParameterId { get; set; }

        [DisplayName("Name")]
        [ZnProperty] public string Name { get; set; } = "Vector";

        [DisplayName("Default Value")]
        [ZnProperty] public Vector4 DefaultValue { get; set; } = new(1.0f, 1.0f, 1.0f, 1.0f);
    }

    /// <summary>
    /// Material Parameter Collection 資産(Docs/Design/MaterialParameterCollection.md)。名前付きのスカラ/ベクトル
    /// パラメータの集まりで、複数のマテリアルが Collection Parameter ノードで同じ値を参照する(UE の Material Parameter
    /// Collection と同形)。値はランタイムに C#(<c>ResMaterialParameterCollection.SetScalar</c>)から書き換えられ、
    /// 参照する全マテリアルに次フレームから効く。
    /// cook: スカラ→ベクトルの順に **1 パラメータ = 1 float4 レジスタ**で並べた product(MaterialParameterCollectionProduct)。
    /// </summary>
    [AssetType(TypeName)]
    public sealed partial class MaterialParameterCollectionAsset : Asset
    {
        /// <summary>アセット型の正典名(C++ ResMaterialParameterCollection::kTypeName と一致)。</summary>
        public const string TypeName = "Zen.MaterialParameterCollection";

        [ObservableProperty]
        [DisplayName("Scalar Parameters")]
        [Category("Parameters")]
        [ZnProperty]
        public partial List<CollectionScalarParameter> ScalarParameters { get; set; } = new();

        [ObservableProperty]
        [DisplayName("Vector Parameters")]
        [Category("Parameters")]
        [ZnProperty]
        public partial List<CollectionVectorParameter> VectorParameters { get; set; } = new();

        /// <summary>パラメータ名の一覧(スカラ→ベクトル。ノードの候補表示用)。</summary>
        public IEnumerable<string> ParameterNames()
        {
            foreach (CollectionScalarParameter scalar in ScalarParameters) { yield return scalar.Name; }
            foreach (CollectionVectorParameter vector in VectorParameters) { yield return vector.Name; }
        }
    }

    /// <summary>"New > Material Parameter Collection"。</summary>
    public sealed class MaterialParameterCollectionFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new MaterialParameterCollectionAsset();
    }

    /// <summary>
    /// Material Parameter Collection を cook する: 編集表現 → <c>MaterialParameterCollectionProduct</c>(ZPRB)。
    /// レジスタ割付 = スカラ(宣言順)→ ベクトル(宣言順)。同名の重複は後の行を捨てて警告(ノード/スクリプトは名前で引くため)。
    /// 参照(Import)は無い。
    /// </summary>
    public sealed class MaterialParameterCollectionCooker : AssetCooker<MaterialParameterCollectionAsset>
    {
        public override string CacheStamp => $"MaterialParameterCollectionCooker/1/{MaterialParameterCollectionProductWriter.ProductVersion:X8}";

        public MaterialParameterCollectionCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(MaterialParameterCollectionAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var warnings = new List<string>();
            byte[] payload = Build(asset, warnings).Build();
            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = MaterialParameterCollectionProductWriter.ProductVersion,
                IsProduct = true,
            };
            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。</summary>
        public static MaterialParameterCollectionProductWriter Build(MaterialParameterCollectionAsset asset, List<string> warnings)
        {
            var writer = new MaterialParameterCollectionProductWriter();
            var seen = new HashSet<string>(StringComparer.Ordinal);
            uint register = 0;
            foreach (CollectionScalarParameter scalar in asset.ScalarParameters)
            {
                if (scalar == null || !seen.Add(scalar.Name ?? string.Empty))
                {
                    warnings.Add($"パラメータ名 '{scalar?.Name}' が重複しています(後の行を捨てました)。");
                    continue;
                }
                writer.Parameters.Add(new MaterialParameterCollectionEntryData
                {
                    ParameterId = IdOf(scalar.ParameterId, "scalar", scalar.Name ?? string.Empty),
                    Name = scalar.Name ?? string.Empty,
                    RegisterIndex = register++,
                    ComponentCount = 1,
                });
                writer.Defaults.Add(scalar.DefaultValue);
                writer.Defaults.Add(0.0f);
                writer.Defaults.Add(0.0f);
                writer.Defaults.Add(0.0f);
            }
            foreach (CollectionVectorParameter vector in asset.VectorParameters)
            {
                if (vector == null || !seen.Add(vector.Name ?? string.Empty))
                {
                    warnings.Add($"パラメータ名 '{vector?.Name}' が重複しています(後の行を捨てました)。");
                    continue;
                }
                writer.Parameters.Add(new MaterialParameterCollectionEntryData
                {
                    ParameterId = IdOf(vector.ParameterId, "vector", vector.Name ?? string.Empty),
                    Name = vector.Name ?? string.Empty,
                    RegisterIndex = register++,
                    ComponentCount = 4,
                });
                writer.Defaults.Add(vector.DefaultValue.X);
                writer.Defaults.Add(vector.DefaultValue.Y);
                writer.Defaults.Add(vector.DefaultValue.Z);
                writer.Defaults.Add(vector.DefaultValue.W);
            }
            return writer;
        }

        /// <summary>未採番(Guid.Empty)のパラメータは種別+名前から決定的に採番する(再 cook で揺れない)。</summary>
        private static AssetId IdOf(Guid parameterId, string kind, string name)
        {
            if (parameterId != Guid.Empty)
            {
                return AssetId.FromGuid(parameterId);
            }
            byte[] hash = System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes(kind + ":" + name));
            return new AssetId(BitConverter.ToUInt64(hash, 0), BitConverter.ToUInt64(hash, 8));
        }
    }
}
