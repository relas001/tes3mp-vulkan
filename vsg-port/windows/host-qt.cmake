# The downloaded Qt has programs that generate code. They work in Windows, nothing to do there.
if (CMAKE_HOST_WIN32)
    return()
endif()

# Linux can't run them, so the ones of the system are used. They have to be of the same version, 5.15. The names are the
# ones of Arch Linux, other distributions don't have the suffix.
foreach(tool moc rcc uic qmake)
    if (NOT TARGET Qt5::${tool})
        find_program(QT_HOST_${tool} NAMES ${tool}-qt5 ${tool} PATHS /usr/lib/qt5/bin REQUIRED)
        add_executable(Qt5::${tool} IMPORTED GLOBAL)
        set_target_properties(Qt5::${tool} PROPERTIES IMPORTED_LOCATION "${QT_HOST_${tool}}")
    endif()
endforeach()
