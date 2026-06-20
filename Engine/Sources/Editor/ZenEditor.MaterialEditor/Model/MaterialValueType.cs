namespace ZenEditor.MaterialEditor.Model
{
    /// <summary>マテリアル値の型(成分数)。</summary>
    public enum MaterialValueType
    {
        Float1,
        Float2,
        Float3,
        Float4,
    }

    public static class MaterialValueTypeExtensions
    {
        /// <summary>Slang のスカラ/ベクタ型名。</summary>
        public static string SlangType(this MaterialValueType type) => type switch
        {
            MaterialValueType.Float1 => "float",
            MaterialValueType.Float2 => "float2",
            MaterialValueType.Float3 => "float3",
            MaterialValueType.Float4 => "float4",
            _ => "float",
        };

        /// <summary>成分数(スカラ=1)。ブロードキャスト判定に使う。</summary>
        public static int Components(this MaterialValueType type) => type switch
        {
            MaterialValueType.Float1 => 1,
            MaterialValueType.Float2 => 2,
            MaterialValueType.Float3 => 3,
            MaterialValueType.Float4 => 4,
            _ => 1,
        };
    }
}
