target("FileSystem")
    set_kind("static")
    set_group("Engine") 

    add_files("Private/*.cpp")
    add_files("Private/Windows/*.cpp")
    add_headerfiles("Private/Windows/*.h")
    add_headerfiles("Public/ZnFileSystem/*.h")
    add_headerfiles("Public/ZnFileSystem/Windows/*.h")
    add_includedirs(path.join(os.projectdir(), "Engine", "FileSystem", "Public"), {public = true})

    add_rules("mode.debug", "mode.release")