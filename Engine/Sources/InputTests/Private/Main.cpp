#include <gtest/gtest.h>
#include <ZnCore/Memory/Memory.h>

// cross-module の new/delete を Core のエンジンアロケータへ集約する(全 EXE 必須)。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

int main(int argc, char** argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
