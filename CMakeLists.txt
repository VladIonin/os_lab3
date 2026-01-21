project(os_lab3)

set(SOURCES
    src/main.cpp
    src/my_thread.hpp
    src/my_shmem.hpp
)

add_executable(os_lab3 ${SOURCES})

if (NOT WIN32)
    target_link_libraries(os_lab3 rt pthread)
endif (NOT WIN32)
