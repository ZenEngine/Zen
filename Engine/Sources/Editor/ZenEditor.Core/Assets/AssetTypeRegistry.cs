namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeRegistry : IAssetTypeRegistry
    {
        private readonly Dictionary<Type, AssetTypeDescriptor> _types = new();
        private readonly Dictionary<AssetTypeId, Type> _byWireId = new();

        public void RegisterType(AssetTypeDescriptor descriptor)
        {
            _types[descriptor.Type] = descriptor;
            _byWireId[AssetTypeId.Of(descriptor.Type)] = descriptor.Type;
        }

        public bool TryGetType(Type type, out AssetTypeDescriptor descriptor) =>
            _types.TryGetValue(type, out descriptor!);

        public bool TryGetTypeByWireId(AssetTypeId wireId, out Type? type) =>
            _byWireId.TryGetValue(wireId, out type);

        public IReadOnlyCollection<AssetTypeDescriptor> Types => _types.Values;

        public IEnumerable<AssetTypeDescriptor> CreatableTypes =>
            _types.Values.Where(t => t.Factory != null);
    }
}
