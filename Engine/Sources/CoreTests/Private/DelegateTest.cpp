#include <gtest/gtest.h>

#include <ZnCore/Delegate/Delegate.h>
#include <ZnCore/Delegate/MulticastDelegate.h>

#include <memory>
#include <utility>

namespace
{
	int Doubler(int x) { return x * 2; }

	struct Counter
	{
		int value{ 0 };
		int Add(int x) { value += x; return value; }
		void Bump(int x) { value += x; }
		int Peek() const { return value; }
	};

	//============================ 単一キャスト ============================

	TEST(DelegateTest, SingleLambda)
	{
		auto d = zen::TDelegate<int(int)>::CreateLambda([](int x) { return x + 1; });
		EXPECT_TRUE(d.IsBound());
		EXPECT_EQ(d.Execute(10), 11);
	}

	TEST(DelegateTest, SingleStatic)
	{
		auto d = zen::TDelegate<int(int)>::CreateStatic(&Doubler);
		EXPECT_EQ(d.Execute(21), 42);
	}

	TEST(DelegateTest, SingleRawMember)
	{
		Counter c{};
		auto d = zen::TDelegate<int(int)>::CreateRaw(&c, &Counter::Add);
		EXPECT_EQ(d.Execute(5), 5);
		EXPECT_EQ(d.Execute(3), 8);
		EXPECT_EQ(c.value, 8);

		auto dc = zen::TDelegate<int()>::CreateRaw(&c, &Counter::Peek);
		EXPECT_EQ(dc.Execute(), 8);
	}

	TEST(DelegateTest, ExecuteIfBoundUnbound)
	{
		zen::TDelegate<int(int)> d{};
		EXPECT_FALSE(d.IsBound());
		EXPECT_EQ(d.ExecuteIfBound(99), 0);
	}

	TEST(DelegateTest, MoveTransfersBinding)
	{
		auto d = zen::TDelegate<int(int)>::CreateLambda([](int x) { return x * 3; });
		auto moved = std::move(d);
		EXPECT_TRUE(moved.IsBound());
		EXPECT_FALSE(d.IsBound());
		EXPECT_EQ(moved.Execute(4), 12);
	}

	TEST(DelegateTest, MoveOnlyCaptureIsSafe)
	{
		// move-only(unique_ptr)を掴む lambda を move しても安全(memcpy しない)。
		auto up = std::make_unique<int>(42);
		auto d = zen::TDelegate<int()>::CreateLambda([p = std::move(up)]() { return *p; });
		auto d2 = std::move(d);
		EXPECT_EQ(d2.Execute(), 42);
	}

	TEST(DelegateTest, SpWeakBindingExpires)
	{
		auto sp = std::make_shared<Counter>();
		auto d = zen::TDelegate<int(int)>::CreateSp(sp, &Counter::Add);
		EXPECT_EQ(d.Execute(7), 7);

		std::weak_ptr<Counter> weak{ sp };
		sp.reset(); // オブジェクト破棄
		EXPECT_TRUE(weak.expired());
		// 失効後は no-op(戻り値は値初期化)。アサート無しでクラッシュしない。
		EXPECT_EQ(d.Execute(100), 0);
	}

	TEST(DelegateTest, SpWeakBindingVoid)
	{
		auto sp = std::make_shared<Counter>();
		auto d = zen::TDelegate<void(int)>::CreateSp(sp, &Counter::Bump);
		d.Execute(5);
		EXPECT_EQ(sp->value, 5);
		sp.reset();
		d.Execute(9); // no-op、クラッシュしない
	}

	//============================ マルチキャスト ============================

	TEST(MulticastDelegateTest, BasicBroadcast)
	{
		zen::TMulticastDelegate<void(int)> ev;
		int sum = 0;
		auto h1 = ev.Connect([&](int v) { sum += v; });
		auto h2 = ev.Connect([&](int v) { sum += v * 10; });
		ev.Broadcast(2);
		EXPECT_EQ(sum, 22);
	}

	TEST(MulticastDelegateTest, RaiiAutoDisconnect)
	{
		zen::TMulticastDelegate<void(int)> ev;
		int sum = 0;
		auto h1 = ev.Connect([&](int v) { sum += v; });
		{
			auto h2 = ev.Connect([&](int v) { sum += v * 10; });
			ev.Broadcast(1); // 1 + 10
			EXPECT_EQ(sum, 11);
		} // h2 破棄 → 自動解除
		ev.Broadcast(1); // h1 のみ
		EXPECT_EQ(sum, 12);
	}

	TEST(MulticastDelegateTest, ExplicitDisconnect)
	{
		zen::TMulticastDelegate<void()> ev;
		int count = 0;
		auto h = ev.Connect([&]() { ++count; });
		ev.Broadcast();
		EXPECT_EQ(count, 1);
		h.Disconnect();
		EXPECT_FALSE(h.IsConnected());
		ev.Broadcast();
		EXPECT_EQ(count, 1);
	}

	TEST(MulticastDelegateTest, HandlerMoveFollowsConnection)
	{
		zen::TMulticastDelegate<void()> ev;
		int count = 0;
		auto h = ev.Connect([&]() { ++count; });
		auto moved = std::move(h);
		EXPECT_TRUE(moved.IsConnected());
		EXPECT_FALSE(h.IsConnected());
		ev.Broadcast();
		EXPECT_EQ(count, 1);
	}

	TEST(MulticastDelegateTest, DestroyingEventDisconnectsHandlers)
	{
		zen::TMulticastDelegate<void()>::Handler h;
		{
			zen::TMulticastDelegate<void()> ev;
			h = ev.Connect([]() {});
			EXPECT_TRUE(h.IsConnected());
		} // ev 破棄 → ハンドラ側も切断される(以後 Disconnect は安全)
		EXPECT_FALSE(h.IsConnected());
	}

	TEST(MulticastDelegateTest, ReentrantConnectIsDeferred)
	{
		zen::TMulticastDelegate<void()> ev;
		int aCount = 0, bCount = 0;
		zen::TMulticastDelegate<void()>::Handler hb;
		auto ha = ev.Connect([&]() {
			++aCount;
			if (!hb.IsConnected())
			{
				hb = ev.Connect([&]() { ++bCount; }); // broadcast 中の接続
			}
		});
		ev.Broadcast(); // a 実行、b は遅延接続(この回は呼ばれない)
		EXPECT_EQ(aCount, 1);
		EXPECT_EQ(bCount, 0);
		ev.Broadcast(); // a, b 両方
		EXPECT_EQ(aCount, 2);
		EXPECT_EQ(bCount, 1);
	}

	TEST(MulticastDelegateTest, ReentrantDisconnectIsSafe)
	{
		zen::TMulticastDelegate<void()> ev;
		int c1 = 0, c2 = 0, c3 = 0;
		zen::TMulticastDelegate<void()>::Handler h3;
		auto h1 = ev.Connect([&]() { ++c1; });
		auto h2 = ev.Connect([&]() { ++c2; h3.Disconnect(); }); // broadcast 中に h3 を解除
		h3 = ev.Connect([&]() { ++c3; });

		ev.Broadcast(); // h1, h2(h3を解除), h3 は無効化済みで呼ばれない
		EXPECT_EQ(c1, 1);
		EXPECT_EQ(c2, 1);
		EXPECT_EQ(c3, 0);

		ev.Broadcast(); // h3 は解除済み
		EXPECT_EQ(c1, 2);
		EXPECT_EQ(c2, 2);
		EXPECT_EQ(c3, 0);
	}
}
