#include <gtest/gtest.h>

#include <ZnCore/Memory/RefCountPtr.h>

#include <concepts>
#include <utility>

namespace
{
	struct LifetimeState
	{
		int addRefCalls{};
		int releaseCalls{};
		int destroyed{};
	};

	class RefCountedBase
	{
	public:
		explicit RefCountedBase(LifetimeState& state)
			: _state{ state }
		{
		}

		virtual ~RefCountedBase()
		{
			++_state.destroyed;
		}

		void AddRef()
		{
			++_referenceCount;
			++_state.addRefCalls;
		}

		void Release()
		{
			++_state.releaseCalls;
			if (--_referenceCount == 0)
			{
				delete this;
			}
		}

		[[nodiscard]] int ReferenceCount() const
		{
			return _referenceCount;
		}

	private:
		LifetimeState& _state;
		int _referenceCount{};
	};

	struct PointerAdjustmentPadding
	{
		virtual ~PointerAdjustmentPadding() = default;
		int padding{};
	};

	class RefCountedDerived final : public PointerAdjustmentPadding, public RefCountedBase
	{
	public:
		explicit RefCountedDerived(LifetimeState& state)
			: RefCountedBase{ state }
		{
		}
	};

	struct Unrelated
	{
		void AddRef() {}
		void Release() {}
	};

	void CreateRefCounted(LifetimeState& state, RefCountedBase** result)
	{
		RefCountedBase* object{ new RefCountedBase{ state } };
		object->AddRef();
		*result = object;
	}

	static_assert(std::constructible_from<zen::TRefCountPtr<RefCountedBase>, RefCountedDerived*>);
	static_assert(!std::constructible_from<zen::TRefCountPtr<RefCountedBase>, Unrelated*>);
}

TEST(RefCountPtrTest, RawPointerAddsReferenceAndDestructorReleasesIt)
{
	LifetimeState state{};
	RefCountedBase* object{ new RefCountedBase{ state } };

	{
		const zen::TRefCountPtr<RefCountedBase> pointer{ object };
		EXPECT_EQ(pointer.Get(), object);
		EXPECT_EQ(object->ReferenceCount(), 1);
		EXPECT_EQ(state.addRefCalls, 1);
	}

	EXPECT_EQ(state.releaseCalls, 1);
	EXPECT_EQ(state.destroyed, 1);
}

TEST(RefCountPtrTest, AdoptedPointerDoesNotAddAnotherReference)
{
	LifetimeState state{};
	RefCountedBase* object{ new RefCountedBase{ state } };
	object->AddRef();

	{
		const zen::TRefCountPtr<RefCountedBase> pointer{ object, false };
		EXPECT_EQ(object->ReferenceCount(), 1);
		EXPECT_EQ(state.addRefCalls, 1);
	}

	EXPECT_EQ(state.releaseCalls, 1);
	EXPECT_EQ(state.destroyed, 1);
}

TEST(RefCountPtrTest, CopyAndMoveMaintainExactReferenceCount)
{
	LifetimeState state{};
	zen::TRefCountPtr<RefCountedBase> first{ new RefCountedBase{ state } };

	{
		zen::TRefCountPtr<RefCountedBase> copy{ first };
		EXPECT_EQ(first->ReferenceCount(), 2);

		zen::TRefCountPtr<RefCountedBase> moved{ std::move(copy) };
		EXPECT_EQ(copy, nullptr);
		EXPECT_EQ(moved->ReferenceCount(), 2);

		first = first;
		first = std::move(first);
		EXPECT_EQ(first->ReferenceCount(), 2);
	}

	EXPECT_EQ(first->ReferenceCount(), 1);
	EXPECT_EQ(state.addRefCalls, 2);
	EXPECT_EQ(state.releaseCalls, 1);
}

TEST(RefCountPtrTest, DerivedPointerConvertsToBaseForCopyAndMove)
{
	LifetimeState state{};
	zen::TRefCountPtr<RefCountedDerived> derived{ new RefCountedDerived{ state } };
	RefCountedBase* baseAddress{ derived.Get() };

	{
		zen::TRefCountPtr<RefCountedBase> copiedBase{ derived };
		EXPECT_EQ(copiedBase.Get(), baseAddress);
		EXPECT_EQ(copiedBase->ReferenceCount(), 2);
	}

	zen::TRefCountPtr<RefCountedBase> movedBase{ std::move(derived) };
	EXPECT_EQ(derived, nullptr);
	EXPECT_EQ(movedBase.Get(), baseAddress);
	EXPECT_EQ(movedBase->ReferenceCount(), 1);
}

TEST(RefCountPtrTest, AssignmentReleasesPreviousObject)
{
	LifetimeState firstState{};
	LifetimeState secondState{};
	zen::TRefCountPtr<RefCountedBase> pointer{ new RefCountedBase{ firstState } };
	RefCountedBase* second{ new RefCountedBase{ secondState } };

	pointer = second;

	EXPECT_EQ(firstState.destroyed, 1);
	EXPECT_EQ(pointer.Get(), second);
	EXPECT_EQ(second->ReferenceCount(), 1);
}

TEST(RefCountPtrTest, ResetAndDetachTransferLifetimeResponsibility)
{
	LifetimeState resetState{};
	zen::TRefCountPtr<RefCountedBase> resetPointer{ new RefCountedBase{ resetState } };
	resetPointer.Reset();
	EXPECT_EQ(resetPointer, nullptr);
	EXPECT_EQ(resetState.destroyed, 1);

	LifetimeState detachState{};
	zen::TRefCountPtr<RefCountedBase> detachPointer{ new RefCountedBase{ detachState } };
	RefCountedBase* detached{ detachPointer.Detach() };
	EXPECT_EQ(detachPointer, nullptr);
	EXPECT_EQ(detachState.releaseCalls, 0);
	detached->Release();
	EXPECT_EQ(detachState.destroyed, 1);
}

TEST(RefCountPtrTest, GetInitAddressReleasesOldObjectBeforeReceivingNewOne)
{
	LifetimeState oldState{};
	LifetimeState newState{};
	zen::TRefCountPtr<RefCountedBase> pointer{ new RefCountedBase{ oldState } };

	CreateRefCounted(newState, pointer.GetInitAddress());

	EXPECT_EQ(oldState.destroyed, 1);
	EXPECT_EQ(pointer->ReferenceCount(), 1);
	EXPECT_EQ(newState.addRefCalls, 1);
}

TEST(RefCountPtrTest, SafeReleaseReleasesOnceAndClearsPointer)
{
	LifetimeState state{};
	RefCountedBase* pointer{ new RefCountedBase{ state } };
	pointer->AddRef();

	zen::SafeRelease(pointer);

	EXPECT_EQ(pointer, nullptr);
	EXPECT_EQ(state.releaseCalls, 1);
	EXPECT_EQ(state.destroyed, 1);

	zen::SafeRelease(pointer);
	EXPECT_EQ(state.releaseCalls, 1);
}
