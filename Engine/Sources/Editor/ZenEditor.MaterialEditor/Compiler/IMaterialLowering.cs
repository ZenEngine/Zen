using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.Compiler
{
    /// <summary>
    /// ノードを IR へ lower する文脈。入力ピンに繋がる式(接続元ノードの IR、未接続なら既定定数)を解決し、
    /// 型エラー等の診断をノード付きで記録する。
    /// </summary>
    public interface IMaterialLowering
    {
        MaterialExpr LowerInput(NodePin inputPin);

        void Error(MaterialNode? node, string message);
    }

    /// <summary>スカラ↔ベクタのブロードキャスト規則。</summary>
    public static class MaterialTypeRules
    {
        /// <summary>
        /// 二項演算の結果型を決める。一致 or 片方スカラ → 広い方。異なるベクタ幅同士は不可。
        /// </summary>
        public static bool TryCombine(MaterialValueType a, MaterialValueType b, out MaterialValueType result)
        {
            if (a == b)
            {
                result = a;
                return true;
            }
            if (a == MaterialValueType.Float1)
            {
                result = b;
                return true;
            }
            if (b == MaterialValueType.Float1)
            {
                result = a;
                return true;
            }
            result = a.Components() >= b.Components() ? a : b;
            return false; // 異なるベクタ幅 → 型不一致
        }

        /// <summary>from を to へブロードキャスト可能か(同型 or スカラ → ベクタ)。</summary>
        public static bool CanBroadcast(MaterialValueType from, MaterialValueType to) =>
            from == to || from == MaterialValueType.Float1;
    }
}
