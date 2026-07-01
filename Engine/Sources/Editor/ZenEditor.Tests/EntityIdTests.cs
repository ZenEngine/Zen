using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;
using Xunit;

namespace ZenEditor.Tests
{
    public class EntityIdTests
    {
        [Fact]
        public void None_IsInvalid()
        {
            Assert.False(EntityId.None.IsValid);
            Assert.False(ComponentId.None.IsValid);
            Assert.Equal(0UL, EntityId.None.Value);
        }

        [Fact]
        public void NonZero_IsValid()
        {
            Assert.True(new EntityId(1).IsValid);
            Assert.True(new ComponentId(42).IsValid);
        }

        [Fact]
        public void EditorRange_IsNotRuntimeSpawned()
        {
            Assert.False(new EntityId(1).IsRuntimeSpawned);
            Assert.False(new EntityId(EntityId.RuntimeRangeStart - 1).IsRuntimeSpawned);
        }

        [Fact]
        public void RuntimeRange_IsRuntimeSpawned()
        {
            Assert.True(new EntityId(EntityId.RuntimeRangeStart).IsRuntimeSpawned);
            Assert.True(new ComponentId(ComponentId.RuntimeRangeStart | 7).IsRuntimeSpawned);
        }

        [Fact]
        public void ValueEquality_AndComparison()
        {
            Assert.Equal(new EntityId(5), new EntityId(5));
            Assert.NotEqual(new EntityId(5), new EntityId(6));
            Assert.True(new EntityId(5).CompareTo(new EntityId(6)) < 0);
        }

        [Fact]
        public void Entity_CarriesId_ViaInit()
        {
            var e = new Entity("root") { Id = new EntityId(123), Revision = 2 };
            Assert.Equal(new EntityId(123), e.Id);
            Assert.Equal(2u, e.Revision);
        }
    }
}
