using ZenEditor.Core.Serialization;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    public sealed class MaterialCompileArtifact
    {
        [ZField(1)] public string Source { get; set; } = string.Empty;
        [ZField(2)] public string MaterialTypeName { get; set; } = string.Empty;
        [ZField(3)] public string ParameterTypeName { get; set; } = string.Empty;
        [ZField(4)] public bool HasErrors { get; set; }
        [ZField(5)] public List<MaterialParameterLayout> Parameters { get; set; } = new();

        /// <summary>参照テクスチャの割付。後段の cook が <see cref="MaterialTextureBindingLayout.Texture"/> → SrvIndex を解決する。</summary>
        [ZField(6)] public List<MaterialTextureBindingLayout> Textures { get; set; } = new();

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
                    Name = parameter.Name,
                    Field = parameter.Field,
                    Type = parameter.Type,
                    DefaultValue = parameter.Value,
                });
            }

            for (int i = 0; i < result.Textures.Count; i++)
            {
                MaterialTextureBinding binding = result.Textures[i];
                artifact.Textures.Add(new MaterialTextureBindingLayout
                {
                    Index = i,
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
        [ZField(1)] public int Index { get; set; }
        [ZField(2)] public string Name { get; set; } = string.Empty;
        [ZField(3)] public string Field { get; set; } = string.Empty;
        [ZField(4)] public AssetId Texture { get; set; }
    }

    public sealed class MaterialParameterLayout
    {
        [ZField(1)] public int Index { get; set; }
        [ZField(2)] public string Name { get; set; } = string.Empty;
        [ZField(3)] public string Field { get; set; } = string.Empty;
        [ZField(4)] public MaterialValueType Type { get; set; }
        [ZField(5)] public float DefaultValue { get; set; }
    }
}
