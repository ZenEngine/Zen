using System;
using ZenEditor.Core.Serialization;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    public sealed class MaterialCompileArtifact
    {
        [ZnProperty] public string Source { get; set; } = string.Empty;
        [ZnProperty] public string MaterialTypeName { get; set; } = string.Empty;
        [ZnProperty] public string ParameterTypeName { get; set; } = string.Empty;
        [ZnProperty] public bool HasErrors { get; set; }
        [ZnProperty] public List<MaterialParameterLayout> Parameters { get; set; } = new();

        /// <summary>参照テクスチャの割付。後段の cook が <see cref="MaterialTextureBindingLayout.Texture"/> → SrvIndex を解決する。</summary>
        [ZnProperty] public List<MaterialTextureBindingLayout> Textures { get; set; } = new();

        public static MaterialCompileArtifact FromResult(SlangCompileResult result, bool hasErrors)
        {
            var artifact = new MaterialCompileArtifact
            {
                Source = result.Source,
                MaterialTypeName = result.MaterialTypeName,
                ParameterTypeName = result.ParameterTypeName,
                HasErrors = hasErrors,
            };

            for (int i = 0; i < result.Parameters.Count; i++)
            {
                MaterialParameter parameter = result.Parameters[i];
                artifact.Parameters.Add(new MaterialParameterLayout
                {
                    Index = i,
                    Id = parameter.Id,
                    Name = parameter.Name,
                    Field = parameter.Field,
                    Type = parameter.Type,
                    DefaultValue = parameter.Value.X,
                    DefaultVector = parameter.Value,
                });
            }

            for (int i = 0; i < result.Textures.Count; i++)
            {
                MaterialTextureBinding binding = result.Textures[i];
                artifact.Textures.Add(new MaterialTextureBindingLayout
                {
                    Index = i,
                    Id = binding.Id,
                    Name = binding.Name,
                    Field = binding.Field,
                    Texture = binding.Texture,
                });
            }

            return artifact;
        }
    }

    public sealed class MaterialTextureBindingLayout
    {
        [ZnProperty] public int Index { get; set; }

        /// <summary>パラメータの同一性(オーサリング側ノードの ParameterId)。リネーム不変。</summary>
        [ZnProperty] public Guid Id { get; set; }

        /// <summary>表示名。同一性ではなく、名前引き API/UI 用の副索引。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public string Field { get; set; } = string.Empty;
        [ZnProperty] public AssetId Texture { get; set; }
    }

    public sealed class MaterialParameterLayout
    {
        [ZnProperty] public int Index { get; set; }

        /// <summary>パラメータの同一性(オーサリング側ノードの ParameterId)。リネーム不変。</summary>
        [ZnProperty] public Guid Id { get; set; }

        /// <summary>表示名。同一性ではなく、名前引き API/UI 用の副索引。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public string Field { get; set; } = string.Empty;
        [ZnProperty] public MaterialValueType Type { get; set; }

        /// <summary>
        /// 既定値の先頭成分。歴史的フィールドで、**wire 型(Fixed32)を変えられない**ため float のまま維持
        /// (ZTFS は wire 型不一致で fail-loud)。全成分は <see cref="DefaultVector"/> を見る。
        /// </summary>
        [ZnProperty] public float DefaultValue { get; set; }

        /// <summary>既定値の全成分(使用成分数は <see cref="Type"/> が決める)。旧ファイルは欠落 = 既定 0。</summary>
        [ZnProperty] public Mathematics.Vector4 DefaultVector { get; set; }
    }
}
