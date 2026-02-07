project(ConsoleVariableExample CXX)

add_executable(ConsoleVariableExample
	main.cpp
)

target_compile_features(ConsoleVariableExample PRIVATE cxx_std_20)

target_link_libraries(ConsoleVariableExample
	PRIVATE
		Core
)

set_target_properties(ConsoleVariableExample
	PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Examples
)

# リンカー最適化テスト
add_executable(LinkerOptimizationTest
	linker_optimization_test.cpp
)

target_compile_features(LinkerOptimizationTest PRIVATE cxx_std_20)

target_link_libraries(LinkerOptimizationTest
	PRIVATE
		Core
)

set_target_properties(LinkerOptimizationTest
	PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		FOLDER Examples
)
