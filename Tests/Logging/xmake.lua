add_requires("gtest")

target("LoggingTests")
    set_kind("binary")
    set_group("Tests") 
    add_files("Private/*.cpp")  -- テストコードを指定
    add_packages("gtest")
    add_deps("Logging")
    add_deps("FileSystem")
    add_rules("mode.debug", "mode.release")