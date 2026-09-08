#include <gtest/gtest.h>

#include <ZnCore/Memory/Memory.h>

// テスト exe も 1 回だけ new/delete を Core のエンジンアロケータへ寄せる(全 EXE/DLL 必須)。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

int main(int argc, char** argv)
{
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
