// テスト専用(RendererTests VolumetricFogVolumeTest)。積分済みフォグボリュームの読み方(ZnShaders.Shading.VolumetricFogVolume)
// を、書き手の契約「integrated[s] = 境界 s+1 までの累積」どおりに読めているかを確かめる。参照されない限り PSO 化されない。
import ZnShaders.Shading.VolumetricFogVolume;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(静的サンプラの正典)

struct FogVolumeTestConstants
{
    uint volumeUav;   // RWTexture3D<float4>(1×1×N)
    uint volumeSrv;
    uint viewZSrv;    // ByteAddressBuffer: float × count(視線距離)
    uint resultUav;   // RWByteAddressBuffer: float4 × count
    uint count;
    float fogFar;
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<FogVolumeTestConstants> gFogVolumeTest : register(b2);

// integrated[s] = 「境界 s+1 までの累積」= s + 1 を書く。正しく読めば境界 b でちょうど b が返る(b < 1 は 0 との補間で b)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsFogVolumeTestFill(uint3 dtid : SV_DispatchThreadID)
{
    RWTexture3D<float4> volume = (DescriptorHandle<RWTexture3D<float4>>)gFogVolumeTest.volumeUav;
    uint width;
    uint height;
    uint depth;
    volume.GetDimensions(width, height, depth);
    if (dtid.x < depth)
    {
        volume[uint3(0, 0, dtid.x)] = float4(float(dtid.x + 1), 0.0, 0.0, 1.0);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsFogVolumeTestSample(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gFogVolumeTest.count)
    {
        return;
    }
    Texture3D<float4> volume = (DescriptorHandle<Texture3D<float4>>)gFogVolumeTest.volumeSrv;
    ByteAddressBuffer viewZs = (DescriptorHandle<ByteAddressBuffer>)gFogVolumeTest.viewZSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gFogVolumeTest.resultUav;
    const float viewZ = asfloat(viewZs.Load(dtid.x * 4u));
    const float4 fog = SampleIntegratedFog(volume, gLinearClamp, float2(0.5, 0.5), viewZ, gFogVolumeTest.fogFar);
    results.Store4(dtid.x * 16u, asuint(fog));
}
