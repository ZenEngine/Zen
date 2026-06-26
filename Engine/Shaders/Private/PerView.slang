module PerView;

struct PerView
{
    float4x4 viewProj;
};

ParameterBlock<PerView> gViewParams;
