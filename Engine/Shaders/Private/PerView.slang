module PerView;

public struct PerView
{
    public float4x4 viewProj;
};

// ルートCBV(GlobalRootSignature の [1] = b1)。C++ は SetFrameConstants(GpuVA) で供給する。
public ConstantBuffer<PerView> gViewParams : register(b1);
