using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N1: schema.json → ZenEditor.SchemaGen が生成する C++ enum ミラーのスモークテスト。
    /// 値は C++ 宣言(RigidBodyComponent.h の zen::PhysicsBodyMotion)と一致していること。
    /// このテストのコンパイル自体が「Engine ビルド → schema.json → 生成」のパイプ疎通確認になる。
    /// </summary>
    public sealed class CppSchemaMirrorTests
    {
        [Fact]
        public void PhysicsBodyMotion_MirrorsCppValues()
        {
            Assert.Equal(0, (int)ZenEditor.Generated.Cpp.PhysicsBodyMotion.Static);
            Assert.Equal(1, (int)ZenEditor.Generated.Cpp.PhysicsBodyMotion.Kinematic);
            Assert.Equal(2, (int)ZenEditor.Generated.Cpp.PhysicsBodyMotion.Dynamic);
        }
    }
}
