# The forum extension: a shared object loaded through the plugin ABI.
#
# It must not link spark_core. Only the header-only JSON library and the
# public SDK header (src/plugin/sdk.h) are allowed, otherwise the extension
# would depend on the core's C++ symbols and break across stdlib versions.
add_library(spark-extension-forum SHARED
  plugin.cpp
  client.cpp
  models.cpp
  text.cpp
  view.cpp
)
set_target_properties(spark-extension-forum PROPERTIES
  OUTPUT_NAME sparkapp-extension-forum
  PREFIX "lib"
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(spark-extension-forum PRIVATE
  "${PROJECT_SOURCE_DIR}/src"
  "${PROJECT_SOURCE_DIR}/extensions/forum")
target_link_libraries(spark-extension-forum PRIVATE spark_json)
target_compile_definitions(spark-extension-forum PRIVATE
  SPARK_TUI_VERSION="${PROJECT_VERSION}")
target_compile_options(spark-extension-forum PRIVATE ${SPARK_TUI_WARNING_FLAGS})

install(TARGETS spark-extension-forum
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/spark-client/plugins"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"  # Windows DLL
        COMPONENT forum)

if(SPARK_TUI_BUILD_TESTS)
  add_executable(spark-extension-forum-tests
    tests/test_forum.cpp
    client.cpp
    models.cpp
    text.cpp
    view.cpp
  )
  target_include_directories(spark-extension-forum-tests PRIVATE
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/extensions/forum")
  target_link_libraries(spark-extension-forum-tests PRIVATE spark_json)
  target_compile_definitions(spark-extension-forum-tests PRIVATE
    SPARK_TUI_VERSION="${PROJECT_VERSION}")
  target_compile_options(spark-extension-forum-tests PRIVATE
    ${SPARK_TUI_WARNING_FLAGS})
  add_test(NAME spark-extension-forum-tests
           COMMAND spark-extension-forum-tests)
endif()
