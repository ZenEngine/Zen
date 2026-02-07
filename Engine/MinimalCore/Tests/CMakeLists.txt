project(MinimalCoreTests CXX)

add_executable(MinimalCoreTests
	ConsoleVariableTest.cpp
)

target_link_libraries(MinimalCoreTests
	PRIVATE
		MinimalCore
		gtest
		gtest_main
)

target_compile_features(MinimalCoreTests PRIVATE cxx_std_20)

set_target_properties(MinimalCoreTests 
	PROPERTIES 
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests"
		FOLDER "Tests"
)

# テストを追加
add_test(NAME MinimalCoreTests COMMAND MinimalCoreTests)
