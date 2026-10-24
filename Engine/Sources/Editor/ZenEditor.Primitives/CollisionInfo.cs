namespace ZenEditor.Primitives
{
    /// <summary>
    /// 衝突チャネル 1 本(wire 形。Docs/Design/CollisionChannels.md)。Bit = 0..31、
    /// DefaultResponse = 0 Ignore / 1 Overlap / 2 Block(C++ PhysicsCollisionResponse と値一致)。
    /// Core(同期メッセージ)と Ipc(ランタイム送信)の両方が使うので leaf の Primitives に置く。
    /// </summary>
    public sealed record CollisionChannelInfo(string Name, byte Bit, byte DefaultResponse);

    /// <summary>衝突プリセット 1 本(名前 → 種別チャネル + 応答表 32 × 2bit。C++ PhysicsCollisionProfile と同じ詰め方)。</summary>
    public sealed record CollisionPresetInfo(string Name, byte ObjectChannel, ulong Responses);
}
