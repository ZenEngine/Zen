project(CoreTests CXX)

# テスト実行可能ファイルを作成
add_executable(ConsoleVariableTests
	ConsoleVariableTests.cpp
)

target_compile_features(ConsoleVariableTests PRIVATE cxx_std_20)

target_link_libraries(ConsoleVariableTests
	PRIVATE
		Core
		gtest
		gtest_main
)

# テストを登録
include(GoogleTest)
gtest_discover_tests(ConsoleVariableTests)

set_target_properties(ConsoleVariableTests
	PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests"
		FOLDER Tests
)
