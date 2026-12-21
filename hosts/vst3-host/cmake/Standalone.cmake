# Run from the host package via pnpm standalone <bundle.vst3> [icon.ico].
cmake_minimum_required(VERSION 3.25)
if(NOT CMAKE_HOST_WIN32 OR CMAKE_ARGC LESS 4 OR CMAKE_ARGC GREATER 5)
  message(FATAL_ERROR "Windows x64 usage: pnpm standalone <bundle.vst3> [icon.ico]")
endif()

file(REAL_PATH "${CMAKE_ARGV3}" plugin)
cmake_path(GET plugin STEM LAST_ONLY app)
cmake_path(GET plugin FILENAME bundle)
if(NOT IS_DIRECTORY "${plugin}" OR NOT bundle MATCHES "[.]vst3$" OR app STREQUAL "" OR
   NOT EXISTS "${plugin}/Contents/x86_64-win/${bundle}")
  message(FATAL_ERROR "Expected a Windows x64 VST3 bundle with a matching binary: ${plugin}")
endif()
set(icon "")
if(CMAKE_ARGC EQUAL 5)
  file(REAL_PATH "${CMAKE_ARGV4}" icon)
  if(NOT EXISTS "${icon}" OR NOT icon MATCHES "[.][iI][cC][oO]$")
    message(FATAL_ERROR "Expected a Windows .ico file: ${icon}")
  endif()
endif()

file(REAL_PATH "${CMAKE_CURRENT_LIST_DIR}/.." host)
set(build "${host}/build/standalone")
cmake_path(IS_PREFIX plugin "${build}" NORMALIZE contains_build)
if(contains_build)
  message(FATAL_ERROR "The source bundle cannot contain the build directory")
endif()
file(GLOB_RECURSE entries LIST_DIRECTORIES true "${plugin}/*")
foreach(entry IN LISTS entries)
  if(IS_SYMLINK "${entry}")
    message(FATAL_ERROR "Portable bundles must contain files, not links: ${entry}")
  endif()
endforeach()

execute_process(COMMAND "${CMAKE_COMMAND}" -S "${host}" -B "${build}" -G Ninja
  -DCMAKE_BUILD_TYPE=Release -DSOUNDOR_VST3_HOST_ASIO=ON "-DSOUNDOR_STANDALONE_ICON=${icon}"
  COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${build}" --target soundor-standalone
  COMMAND_ERROR_IS_FATAL ANY)

# A fresh root keeps stale resources out of later builds and never overwrites
# an existing release. The executable resolves the bundle from its own path.
string(TIMESTAMP stamp "%Y%m%d-%H%M%S")
string(RANDOM LENGTH 6 tag)
set(out "${build}/packages/${stamp}-${tag}")
set(folder "${out}/${app}")
file(MAKE_DIRECTORY "${folder}/licenses")
file(COPY_FILE "${build}/bin/soundor-standalone.exe" "${folder}/${app}.exe")
file(COPY "${plugin}" DESTINATION "${folder}"
  REGEX "/[Cc]ontents/x86_64-win/[^/]*[.](exp|lib|pdb)$" EXCLUDE)
file(COPY "${build}/standalone-licenses/" DESTINATION "${folder}/licenses")
file(COPY_FILE "${host}/LICENSE" "${folder}/licenses/Soundor.txt")
file(COPY_FILE "${host}/native/tools/StandaloneNotices.txt" "${folder}/NOTICES.txt")
execute_process(COMMAND "${folder}/${app}.exe" --check WORKING_DIRECTORY "${out}"
  RESULT_VARIABLE check TIMEOUT 30)
if(NOT check STREQUAL "0")
  message(FATAL_ERROR "The staged app could not load the VST3 as a mono-to-stereo effect (exit ${check})")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${app}.zip" --format=zip -- "${app}"
  WORKING_DIRECTORY "${out}" COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "Standalone app: ${folder}/${app}.exe")
message(STATUS "Portable ZIP: ${out}/${app}.zip")
