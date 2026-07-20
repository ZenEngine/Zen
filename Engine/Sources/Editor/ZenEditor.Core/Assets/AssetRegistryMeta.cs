using System.Reflection;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// RegistryMeta セクションの中身(AssetSystemV2 §4)。FieldId タグ付き(ZTFS)で焼く。
    /// エディタのブラウズ/依存解析は payload を開かずこれと ImportMap だけで完結させる。
    /// [Marcelis] に従い**少数に留める**(プロパティ全量を索引しない)— 追加は設計判断を要する。
    /// </summary>
    public sealed class AssetRegistryMeta
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;

        /// <summary>アセットから表示名を抽出して blob 化する(Name プロパティ規約)。</summary>
        public static byte[] Build(Asset asset)
        {
            var meta = new AssetRegistryMeta
            {
                Name = asset.GetType().GetProperty("Name", BindingFlags.Public | BindingFlags.Instance)
                    ?.GetValue(asset) as string ?? string.Empty,
            };
            return new FieldTaggedSerializer().SerializeRuntime(meta);
        }

        public static AssetRegistryMeta Parse(byte[] blob) =>
            new FieldTaggedSerializer().Deserialize<AssetRegistryMeta>(blob);
    }
}
