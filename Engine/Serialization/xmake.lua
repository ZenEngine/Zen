target("Serialization")
    set_kind("static")
    set_group("Engine") 

    add_files("Private/*.cpp")
    add_headerfiles("Public/ZnSerialization/*.h")
    add_includedirs(path.join(os.projectdir(), "Engine", "Serialization", "Public"), {public = true})