# reckless_download(<url> <file>): a URL's bytes into a file, a transient failure tried again. CMake's own download,
# which FetchContent uses, tries a failed connection again but an HTTP error only once; this tries again on an HTTP 429
# or 5xx, or a connection that failed, timed out, was reset or ended part way (curl's errors 7, 18, 28, 35, 52, 55, 56
# and 92), six tries in all after the waits in RECKLESS_DOWNLOAD_WAITS (4, 8, 16, 32 and 60 seconds), and says so on
# each. Any other failure, or the last, stops the configure with nothing left behind. It checks no hash.
#
# reckless_fetch_content(<name> <url> <sha256> [<FetchContent_Declare options>...]): FetchContent_Declare for a URL with
# its hash, the archive fetched first by reckless_download into <FETCHCONTENT_BASE_DIR>/_downloads/<name>/ and
# FetchContent taking it from there. A hash that is not the pin's stops the configure at once and is never tried again;
# an archive already there at its hash is not fetched again. Where RECKLESS_DOWNLOAD_CACHE names a folder (a CMake
# variable or, failing that, an environment variable of the name; unset or empty, nothing changes), a build tree shares
# its downloads with the others: an archive there at the pinned hash is copied in before any fetch, a file there at any
# other hash is ignored and then replaced, and one fetched is copied there once its hash is checked, so a tree that
# configures a moment later never fetches it. The folder is made if it is missing; a copy that cannot be made is said
# and the configure carries on. Call FetchContent_MakeAvailable (or Populate) as for any
# declared content; the options after the hash (SOURCE_SUBDIR, DOWNLOAD_NO_EXTRACT) go to FetchContent_Declare as given.

include_guard(GLOBAL)
include(FetchContent)

if(NOT DEFINED RECKLESS_DOWNLOAD_WAITS)
    set(RECKLESS_DOWNLOAD_WAITS 4 8 16 32 60)
endif()

function(reckless_download url file)
    set(transient_curl_errors 7 18 28 35 52 55 56 92)
    foreach(wait IN LISTS RECKLESS_DOWNLOAD_WAITS ITEMS 0)
        file(DOWNLOAD "${url}" "${file}" STATUS status LOG log TIMEOUT 300 INACTIVITY_TIMEOUT 60)
        list(GET status 0 code)
        if(code EQUAL 0)
            return()
        endif()
        set(http "")
        if(log MATCHES "returned error: ([0-9]+)")
            set(http "${CMAKE_MATCH_1}")
        endif()
        if(wait STREQUAL "0" OR NOT (http MATCHES "^(5..|429)$" OR code IN_LIST transient_curl_errors))
            break()
        endif()
        message(STATUS "${url}: ${status} ${http}; trying again in ${wait} s")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${wait})
    endforeach()
    file(REMOVE "${file}")
    message(FATAL_ERROR "${url} could not be downloaded: ${status} ${http}")
endfunction()

# The folder of the shared download cache: RECKLESS_DOWNLOAD_CACHE as a variable, else as an environment variable.
# Sets <result> to it, empty where there is none.
function(_reckless_download_cache_folder result)
    set(folder "${RECKLESS_DOWNLOAD_CACHE}")
    if(folder STREQUAL "" AND NOT "$ENV{RECKLESS_DOWNLOAD_CACHE}" STREQUAL "")
        set(folder "$ENV{RECKLESS_DOWNLOAD_CACHE}")
    endif()
    set(${result} "${folder}" PARENT_SCOPE)
endfunction()

function(reckless_fetch_content name url sha256)
    get_filename_component(archive_name "${url}" NAME)
    set(archive "${FETCHCONTENT_BASE_DIR}/_downloads/${name}/${archive_name}")
    string(TOUPPER "${name}" upper_name)
    _reckless_download_cache_folder(cache_folder)
    set(cached "")
    if(NOT cache_folder STREQUAL "")
        set(cached "${cache_folder}/${name}/${archive_name}")
    endif()
    set(had "")
    if(EXISTS "${archive}")
        file(SHA256 "${archive}" had)
    endif()
    if(NOT FETCHCONTENT_SOURCE_DIR_${upper_name} AND NOT FETCHCONTENT_FULLY_DISCONNECTED
       AND NOT had STREQUAL sha256)
        set(is_from_cache FALSE)
        if(NOT cached STREQUAL "" AND EXISTS "${cached}")
            file(SHA256 "${cached}" cached_hash)
            if(cached_hash STREQUAL sha256)
                get_filename_component(archive_folder "${archive}" DIRECTORY)
                file(MAKE_DIRECTORY "${archive_folder}")
                file(COPY_FILE "${cached}" "${archive}" ONLY_IF_DIFFERENT RESULT copy_result)
                if(copy_result STREQUAL "0")
                    set(is_from_cache TRUE)
                    message(STATUS "${archive_name}: taken from the download cache ${cache_folder}")
                endif()
            else()
                message(STATUS "${cached} is not the pinned file (SHA256 ${cached_hash}); fetching it again")
            endif()
        endif()
        if(NOT is_from_cache)
            reckless_download("${url}" "${archive}")
            file(SHA256 "${archive}" got)
            if(NOT got STREQUAL sha256)
                file(REMOVE "${archive}")
                message(FATAL_ERROR "${url} is not the pinned file: its SHA256 is ${got}, the pin is ${sha256}")
            endif()
            if(NOT cached STREQUAL "")
                # Whole or not at all: a copy made beside the file and renamed into place, which another tree reading the
                # cache as it is written never sees part made.
                get_filename_component(cached_folder "${cached}" DIRECTORY)
                string(RANDOM LENGTH 8 ALPHABET 0123456789abcdef suffix)
                file(MAKE_DIRECTORY "${cached_folder}")
                file(COPY_FILE "${archive}" "${cached}.${suffix}.tmp" RESULT copy_result)
                if(copy_result STREQUAL "0")
                    file(RENAME "${cached}.${suffix}.tmp" "${cached}")
                else()
                    file(REMOVE "${cached}.${suffix}.tmp")
                    message(STATUS "${archive_name} could not be copied to the download cache: ${copy_result}")
                endif()
            endif()
        endif()
    endif()
    FetchContent_Declare(${name} URL "${archive}" URL_HASH SHA256=${sha256} ${ARGN})
endfunction()
