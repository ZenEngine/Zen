using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: World を最初に受けるデバッグ描画(WorldContext / DebugDraw。interop v41)を実 CoreCLR 経由で一巡する。
/// テスト側が World の描画シーンのキュー役(World::SetDebugDrawSink)を付けておき、2 回目の Update の前に外す契約。
/// 結果ビットフラグを自分の X へ書く。期待値 127 =
///   1   WorldContext.Of(this) が有効で、WorldContext.Active と同じ World
///   2   Line(this, …)(Component をそのまま World として渡す)が true
///   4   Sphere / Box / Arrow(Entity を渡す)がすべて true
///   8   無効な WorldContext(default)は false(暗黙の「今の World」へ回さない)
///   16  居ない Entity の WorldContext は無効
///   32  知らない World の番号(壊れた PIE の World 等)は false
///   64  (2 回目)キューが外れた World への Line は false(捨てる)
/// </summary>
[Component]
public sealed class DebugDrawProbeScript : Component
{
    private int _frame;
    private int _flags;

    [Update]
    internal void Update(in TickContext context)
    {
        ++_frame;
        if (_frame == 1)
        {
            RunFirst();
        }
        else if (_frame == 2)
        {
            if (!DebugDraw.Line(this, Vector3.Zero, Vector3.UnitY, DebugDraw.White))
            {
                _flags |= 64;
            }
        }
        else
        {
            return;
        }
        Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale);
        Entity.SetLocalTransform(new Vector3(_flags, 0.0f, 0.0f), rotation, scale);
    }

    private void RunFirst()
    {
        WorldContext self = WorldContext.Of(this);
        if (self.IsValid && self == WorldContext.Active)
        {
            _flags |= 1;
        }

        Vector4 red = new(1.0f, 0.0f, 0.0f, 1.0f);
        // 線 1 本: 2 秒・深度テスト無し(C++ 側が寿命と深度の指定を確かめる)。
        if (DebugDraw.Line(this, new Vector3(0.0f, 0.0f, 0.0f), new Vector3(1.0f, 2.0f, 3.0f), red, seconds: 2.0f, depthTest: false))
        {
            _flags |= 2;
        }

        Entity entity = Entity;
        if (DebugDraw.Sphere(entity, Vector3.Zero, 1.0f, red)
            && DebugDraw.Box(entity, Vector3.Zero, Vector3.One, Quaternion.Identity, red)
            && DebugDraw.Arrow(entity, Vector3.Zero, Vector3.UnitX, red))
        {
            _flags |= 4;
        }

        if (!DebugDraw.Line(default(WorldContext), Vector3.Zero, Vector3.UnitX, red))
        {
            _flags |= 8;
        }

        if (!WorldContext.Of(new Entity(0xFFFF_FFFF_FFFFul)).IsValid)
        {
            _flags |= 16;
        }

        if (!DebugDraw.Line(new WorldContext(self.Id + 100_000ul), Vector3.Zero, Vector3.UnitX, red))
        {
            _flags |= 32;
        }
    }
}
