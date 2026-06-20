using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>空の World アセットを新規作成する(旧 WorldAssetFactory を IAssetCreator へ移行)。</summary>
    public sealed class WorldCreator : IAssetCreator
    {
        public AssetTypeId Type => new("World");
        public string DisplayName => "World";

        public object? CreateDefaultOptions() => null;

        public IAsset Create(object? options, IServiceProvider? services) => new WorldAsset();
    }
}
