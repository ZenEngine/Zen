using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material
{
    public sealed class MaterialCompileArtifact
    {
        public string Source { get; set; } = string.Empty;
        public string MaterialTypeName { get; set; } = string.Empty;
        public string ParameterTypeName { get; set; } = string.Empty;
        public bool HasErrors { get; set; }
        public List<MaterialParameterLayout> Parameters { get; set; } = new();

        /// <summary>参照テクスチャの割付。後段の cook が <see cref="MaterialTextureBindingLayout.Texture"/> → SrvIndex を解決する。</summary>
        public List<MaterialTextureBindingLayout> Textures { get; set; } = new();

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
        public int Index { get; set; }
        public string Name { get; set; } = string.Empty;
        public string Field { get; set; } = string.Empty;
        public AssetId Texture { get; set; }
    }

    public sealed class MaterialParameterLayout
    {
        public int Index { get; set; }
        public string Name { get; set; } = string.Empty;
        public string Field { get; set; } = string.Empty;
        public MaterialValueType Type { get; set; }
        public float DefaultValue { get; set; }
    }
}
