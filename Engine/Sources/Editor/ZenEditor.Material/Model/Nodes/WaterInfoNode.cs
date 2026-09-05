using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 水情報ノード(SingleLayerWater 専用。出力のみ)。エンジンの水テンプレート(WaterMaterial.slang
    /// OceanWaterPixelStage)が evalSurface の前に充填する per-pixel 値を <c>GetOceanWaterInfo()</c> から読む。
    /// 深さで散乱色/吸収を変える、Foam Mask をテクスチャで削る、太陽高度や透過率で時刻ごとの色を
    /// 調整する、といったアート制御をグラフで組むための入口。他モードで使うと cook が診断を出す。
    /// </summary>
    [ZnClass]
    public sealed class WaterInfoNode : MaterialNode
    {
        private readonly NodePin _depth;
        private readonly NodePin _foam;
        private readonly NodePin _waveHeight;
        private readonly NodePin _cameraDistance;
        private readonly NodePin _sunElevation;
        private readonly NodePin _sunTransmittance;
        private readonly NodePin _waveNormal;
        private readonly NodePin _slopeVariance;

        public WaterInfoNode()
        {
            // 出力順は保存済みグラフのピン index 互換のため末尾追加のみ。
            _depth = AddOutput("Depth", MaterialValueType.Float1);                    // 水厚(m)
            _foam = AddOutput("Foam", MaterialValueType.Float1);                      // 蓄積 coverage 0..1
            _waveHeight = AddOutput("Wave Height", MaterialValueType.Float1);         // Σh(m)
            _cameraDistance = AddOutput("Camera Distance", MaterialValueType.Float1); // m
            _sunElevation = AddOutput("Sun Elevation", MaterialValueType.Float1);     // -1..1
            _sunTransmittance = AddOutput("Sun Transmittance", MaterialValueType.Float3);
            _waveNormal = AddOutput("Wave Normal", MaterialValueType.Float3);         // FFT 解析法線(WS)
            _slopeVariance = AddOutput("Slope Variance", MaterialValueType.Float1);   // 未解像傾き分散
        }

        public override string Title => "Water Info";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new WaterInfoExpr("depth", MaterialValueType.Float1) { Source = this };

        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr)
        {
            if (outputPin == _foam) { return new WaterInfoExpr("foam", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _waveHeight) { return new WaterInfoExpr("waveHeight", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _cameraDistance) { return new WaterInfoExpr("cameraDistance", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _sunElevation) { return new WaterInfoExpr("sunElevation", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _sunTransmittance) { return new WaterInfoExpr("sunTransmittance", MaterialValueType.Float3) { Source = this }; }
            if (outputPin == _waveNormal) { return new WaterInfoExpr("waveNormal", MaterialValueType.Float3) { Source = this }; }
            if (outputPin == _slopeVariance) { return new WaterInfoExpr("slopeVariance", MaterialValueType.Float1) { Source = this }; }
            return baseExpr; // Depth
        }
    }
}
