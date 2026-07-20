using System;
using System.Runtime.CompilerServices;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Cook;
using ZenEditor.Mathematics;

namespace ZenEditor.Material
{
    /// <summary>
    /// LinearColor の wire 符号化(不透明 16B = R/G/B/A float LE)。
    /// LinearColor は public フィールドのみ(プロパティ無し)で Struct 経路では空になるため adapter が必須。
    /// 参照ではないので Wire.Bytes — scanner が依存として拾うことはない。
    /// </summary>
    internal sealed class LinearColorWireAdapter : FieldTaggedSerializer.IFieldWireAdapter
    {
        public Type Type => typeof(LinearColor);

        public byte[] Encode(object value)
        {
            var color = (LinearColor)value;
            var bytes = new byte[16];
            BitConverter.TryWriteBytes(bytes.AsSpan(0, 4), color.R);
            BitConverter.TryWriteBytes(bytes.AsSpan(4, 4), color.G);
            BitConverter.TryWriteBytes(bytes.AsSpan(8, 4), color.B);
            BitConverter.TryWriteBytes(bytes.AsSpan(12, 4), color.A);
            return bytes;
        }

        public object Decode(byte[] bytes) => new LinearColor(
            BitConverter.ToSingle(bytes, 0), BitConverter.ToSingle(bytes, 4),
            BitConverter.ToSingle(bytes, 8), BitConverter.ToSingle(bytes, 12));
    }

    internal static class MaterialSerializationInit
    {
        // アセンブリロード時に 1 回(貢献の実行順に依存させない — テスト/CLI でも自動で効く)。
        [ModuleInitializer]
        internal static void Init() => FieldTaggedSerializer.RegisterAdapter(new LinearColorWireAdapter());
    }

    /// <summary>
    /// Material 型(.material)を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。
    /// 純ドメイン層(Core 依存だけ・Extensibility 非依存)で完結する。
    /// </summary>
    public sealed class MaterialContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public MaterialContribution(IAssetTypeRegistry types) => _types = types;

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(MaterialAsset),
                DisplayName = "Material",
                Factory = new MaterialFactory(),
                // .material → 固定 GpuMaterial 中間形式(CookedMaterialV1)へ cook(MVP)。
                Cooker = new MaterialCooker(_types),
                // ランタイム(ResMaterial)はソース(グラフ payload)を読めない → cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
