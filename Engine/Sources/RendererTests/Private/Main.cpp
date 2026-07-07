#include <gtest/gtest.h>

#include <ZnCore/Memory/Memory.h>

ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

int main(int argc, char** argv)
{
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
