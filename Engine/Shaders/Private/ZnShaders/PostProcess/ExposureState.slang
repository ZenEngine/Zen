// 自動露出の状態バッファ({ exposure, ev100, magic } = 12B raw)の共有定義。
// 書き手 = AutoExposure.slang(縮約 CS)、読み手 = Tonemap.slang / DebugView.slang。
// レイアウト・初期化マーカー・「有効なら自動、無ければマニュアル」の解決規則の単一の真実。
module "ZnShaders.PostProcess.ExposureState";

// 適応状態が初期化済みであることを示すマーカー(未初期化 GPU メモリと区別し、初回は目標値へスナップする)。
public static const uint kAutoExposureMagic = 0xA1B2C3D4;
public static const uint kAutoExposureStateExposureOffset = 0; // float 線形露出
public static const uint kAutoExposureStateEv100Offset = 4;    // float 適応後 EV100
public static const uint kAutoExposureStateMagicOffset = 8;    // uint  kAutoExposureMagic
public static const uint kAutoExposureStateBytes = 12;

/**
* 表示露出の解決。状態バッファ SRV が有効(!= 0xFFFFFFFF)かつ初期化済み(magic 一致)ならその露出、
* それ以外(マニュアル露出/自動露出無効/初回未書込)はマニュアル値。
*/
public float ResolveExposure(uint exposureStateSrvIndex, float manualExposure)
{
    if (exposureStateSrvIndex != 0xFFFFFFFF)
    {
        ByteAddressBuffer state = (DescriptorHandle<ByteAddressBuffer>)exposureStateSrvIndex;
        if (state.Load(kAutoExposureStateMagicOffset) == kAutoExposureMagic)
        {
            return asfloat(state.Load(kAutoExposureStateExposureOffset));
        }
    }
    return manualExposure;
}
