namespace ZenEditor.Ipc
{
    /// <summary>
    /// 侵食ベイクのパラメータ(C++ <c>TerrainErosionParams</c> / <c>TerrainErosionBakeMsg</c> と 1:1。既定値も同じ)。
    /// </summary>
    public sealed record TerrainErosionBakeOptions
    {
        public uint Seed { get; init; } = 1;
        public uint DropletCount { get; init; } = 200000;
        public uint MaxLifetime { get; init; } = 64;
        public uint ErosionRadius { get; init; } = 3;
        public uint ThermalIterations { get; init; } = 8;
        public float Inertia { get; init; } = 0.05f;
        public float SedimentCapacityFactor { get; init; } = 4.0f;
        public float MinSedimentCapacity { get; init; } = 0.01f;
        public float DepositSpeed { get; init; } = 0.3f;
        public float ErodeSpeed { get; init; } = 0.3f;
        public float EvaporateSpeed { get; init; } = 0.01f;
        public float Gravity { get; init; } = 4.0f;
        public float InitialWater { get; init; } = 1.0f;
        public float InitialSpeed { get; init; } = 1.0f;
        public float ThermalTalusTan { get; init; } = 0.7f;
        public float ThermalRate { get; init; } = 0.5f;
        public float HeightUnit { get; init; } = 0.01f;
    }
}
