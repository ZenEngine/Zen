#include <gtest/gtest.h>
#include <ZnMinimalCore/RefCountPtr.h>

namespace zen
{
	namespace
	{
		class ITestObject : public IRefCountObject
		{
		public:
			virtual int32_t GetValue() const = 0;
		};

		class TestObject : public RefCounter<ITestObject>
		{
		public:
			explicit TestObject(int32_t value)
				: _value(value)
			{
			}

			int32_t GetValue() const override
			{
				return _value;
			}

		private:
			int32_t _value;
		};

		class DestructionTracker : public RefCounter<IRefCountObject>
		{
		public:
			explicit DestructionTracker(bool& destroyed)
				: _destroyed(destroyed)
			{
			}

			~DestructionTracker()
			{
				_destroyed = true;
			}

		private:
			bool& _destroyed;
		};
	} // anonymous namespace

	// -------------------------------------------------------------------------
	// IRefCountObject
	// -------------------------------------------------------------------------

	TEST(IRefCountObjectTest, IsAbstract)
	{
		static_assert(std::is_abstract_v<IRefCountObject>);
	}

	// -------------------------------------------------------------------------
	// RefCountPtr - 基本操作
	// -------------------------------------------------------------------------

	TEST(RefCountPtrTest, DefaultConstructor_IsNull)
	{
		RefCountPtr<ITestObject> ptr;
		EXPECT_EQ(ptr.Get(), nullptr);
		EXPECT_FALSE(ptr);
	}

	TEST(RefCountPtrTest, NullptrConstructor_IsNull)
	{
		RefCountPtr<ITestObject> ptr(nullptr);
		EXPECT_EQ(ptr.Get(), nullptr);
		EXPECT_FALSE(ptr);
	}

	TEST(RefCountPtrTest, CreateAndAttach_CountStaysAtOne)
	{
		bool destroyed = false;
		{
			RefCountPtr<IRefCountObject> ptr = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
			EXPECT_TRUE(ptr);
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, ExplicitConstructor_AddsRef)
	{
		bool destroyed = false;
		auto* raw = new DestructionTracker(destroyed);
		{
			RefCountPtr<IRefCountObject> ptr(raw);
			EXPECT_TRUE(ptr);
			EXPECT_FALSE(destroyed);
			raw->Release(); // 初期の参照を解放
			EXPECT_FALSE(destroyed); // ptr がまだ保持している
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, CopyConstructor_IncreasesRefCount)
	{
		bool destroyed = false;
		{
			auto ptr1 = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
			{
				RefCountPtr<IRefCountObject> ptr2(ptr1);
				EXPECT_EQ(ptr1.Get(), ptr2.Get());
				EXPECT_FALSE(destroyed);
			}
			EXPECT_FALSE(destroyed); // ptr1 がまだ保持している
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, MoveConstructor_TransfersOwnership)
	{
		bool destroyed = false;
		{
			auto ptr1 = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
			IRefCountObject* raw = ptr1.Get();
			RefCountPtr<IRefCountObject> ptr2(std::move(ptr1));
			EXPECT_EQ(ptr1.Get(), nullptr);
			EXPECT_EQ(ptr2.Get(), raw);
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	// -------------------------------------------------------------------------
	// RefCountPtr - 代入演算子
	// -------------------------------------------------------------------------

	TEST(RefCountPtrTest, CopyAssignment_IncreasesRefCount)
	{
		bool destroyed = false;
		{
			auto ptr1 = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
			RefCountPtr<IRefCountObject> ptr2;
			ptr2 = ptr1;
			EXPECT_EQ(ptr1.Get(), ptr2.Get());
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, MoveAssignment_TransfersOwnership)
	{
		bool destroyed = false;
		{
			auto ptr1 = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
			IRefCountObject* raw = ptr1.Get();
			RefCountPtr<IRefCountObject> ptr2;
			ptr2 = std::move(ptr1);
			EXPECT_EQ(ptr1.Get(), nullptr);
			EXPECT_EQ(ptr2.Get(), raw);
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, NullptrAssignment_Resets)
	{
		bool destroyed = false;
		auto ptr = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
		ptr = nullptr;
		EXPECT_EQ(ptr.Get(), nullptr);
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, SelfAssignment_Safe)
	{
		bool destroyed = false;
		auto ptr = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
		ptr = ptr;
		EXPECT_FALSE(destroyed);
		EXPECT_TRUE(ptr);
	}

	// -------------------------------------------------------------------------
	// RefCountPtr - 操作メソッド
	// -------------------------------------------------------------------------

	TEST(RefCountPtrTest, Reset_ReleasesObject)
	{
		bool destroyed = false;
		auto ptr = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
		ptr.Reset();
		EXPECT_EQ(ptr.Get(), nullptr);
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, Detach_ReturnsRawPointer)
	{
		bool destroyed = false;
		auto* raw = new DestructionTracker(destroyed);
		{
			auto ptr = RefCountPtr<IRefCountObject>::Create(raw);
			IRefCountObject* detached = ptr.Detach();
			EXPECT_EQ(ptr.Get(), nullptr);
			EXPECT_EQ(detached, raw);
			EXPECT_FALSE(destroyed);
			detached->Release();
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, Attach_DoesNotAddRef)
	{
		bool destroyed = false;
		auto* raw = new DestructionTracker(destroyed);
		{
			RefCountPtr<IRefCountObject> ptr;
			ptr.Attach(raw); // AddRef を呼ばない
			EXPECT_EQ(ptr.Get(), raw);
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCountPtrTest, DereferenceOperators_Work)
	{
		auto ptr = MakeRefCounted<TestObject>(42);
		EXPECT_EQ(ptr->GetValue(), 42);
		EXPECT_EQ((*ptr).GetValue(), 42);
	}

	TEST(RefCountPtrTest, EqualityOperators_Work)
	{
		auto ptr1 = MakeRefCounted<TestObject>(1);
		RefCountPtr<TestObject> ptr2(ptr1);
		RefCountPtr<TestObject> ptr3;

		EXPECT_TRUE(ptr1 == ptr2);
		EXPECT_FALSE(ptr1 != ptr2);
		EXPECT_TRUE(ptr1 != ptr3);
		EXPECT_FALSE(ptr1 == ptr3);
		EXPECT_TRUE(ptr3 == nullptr);
		EXPECT_FALSE(ptr1 == nullptr);
	}

	// -------------------------------------------------------------------------
	// RefCountPtr - 変換コンストラクタ
	// -------------------------------------------------------------------------

	TEST(RefCountPtrTest, UpcastCopy_Works)
	{
		auto derived = MakeRefCounted<TestObject>(10);
		RefCountPtr<ITestObject> base(derived);
		EXPECT_EQ(base->GetValue(), 10);
	}

	TEST(RefCountPtrTest, UpcastMove_Works)
	{
		auto derived = MakeRefCounted<TestObject>(20);
		TestObject* raw = derived.Get();
		RefCountPtr<ITestObject> base(std::move(derived));
		EXPECT_EQ(derived.Get(), nullptr);
		EXPECT_EQ(base.Get(), raw);
		EXPECT_EQ(base->GetValue(), 20);
	}

	// -------------------------------------------------------------------------
	// MakeRefCounted
	// -------------------------------------------------------------------------

	TEST(MakeRefCountedTest, CreatesObjectWithCorrectArgs)
	{
		auto ptr = MakeRefCounted<TestObject>(99);
		EXPECT_TRUE(ptr);
		EXPECT_EQ(ptr->GetValue(), 99);
	}

	TEST(MakeRefCountedTest, ObjectDestroyedWhenLastRefDropped)
	{
		bool destroyed = false;
		{
			auto ptr = MakeRefCounted<DestructionTracker>(destroyed);
			EXPECT_FALSE(destroyed);
		}
		EXPECT_TRUE(destroyed);
	}

	TEST(MakeRefCountedTest, MultipleRefsDelayDestruction)
	{
		bool destroyed = false;
		auto ptr1 = MakeRefCounted<DestructionTracker>(destroyed);
		{
			auto ptr2 = ptr1;
			EXPECT_FALSE(destroyed);
		}
		EXPECT_FALSE(destroyed);
		ptr1.Reset();
		EXPECT_TRUE(destroyed);
	}

	// -------------------------------------------------------------------------
	// RefCounter
	// -------------------------------------------------------------------------

	TEST(RefCounterTest, InitialRefCountIsOne)
	{
		// RefCounter のコンストラクタは count=1 で開始する
		// Attach() を使うと AddRef を呼ばないため count=1 のまま
		bool destroyed = false;
		auto ptr = RefCountPtr<IRefCountObject>::Create(new DestructionTracker(destroyed));
		EXPECT_FALSE(destroyed);
		ptr.Reset();
		EXPECT_TRUE(destroyed);
	}

	TEST(RefCounterTest, AddRefAndRelease_ManagesLifetime)
	{
		bool destroyed = false;
		auto* raw = new DestructionTracker(destroyed);
		EXPECT_EQ(raw->AddRef(), static_cast<uint32_t>(2));
		EXPECT_EQ(raw->Release(), static_cast<uint32_t>(1));
		EXPECT_FALSE(destroyed);
		EXPECT_EQ(raw->Release(), static_cast<uint32_t>(0));
		EXPECT_TRUE(destroyed);
	}

} // namespace zen
