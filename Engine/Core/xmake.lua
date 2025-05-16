target("Core")
    set_kind("static")
    set_group("Engine") 

    add_files("Private/*.cpp")

    add_includedirs("Public", {public = true})