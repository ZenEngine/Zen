namespace ZenEditor.Core.Assets
{
    public interface IAssetTypeRegistry
    {
        void RegisterType(AssetTypeDescriptor descriptor);

        bool TryGetType(Type type, out AssetTypeDescriptor descriptor);

        bool TryGetTypeByWireId(uint wireId, out Type? type);

        IReadOnlyCollection<AssetTypeDescriptor> Types { get; }

        IEnumerable<AssetTypeDescriptor> CreatableTypes { get; }
    }
}
