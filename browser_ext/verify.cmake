# Stage the browser extension into the build tree and sanity-check it.
#
# Invoked by the `browser_ext` target:
#   cmake -DBROWSER_EXT_SRC=... -DBROWSER_EXT_STAGE=... -P browser_ext/verify.cmake
#
# The extension is plain JS/HTML/PNG — there is nothing to compile. What can
# actually break is packaging: a manifest that no longer parses, or a file the
# manifest references having been renamed or deleted. Those are the failures
# Chrome reports as a generic "Failed to load extension" with no detail, so they
# are worth catching at build time.

if(NOT BROWSER_EXT_SRC)
    message(FATAL_ERROR "BROWSER_EXT_SRC is not set")
endif()
if(NOT BROWSER_EXT_STAGE)
    message(FATAL_ERROR "BROWSER_EXT_STAGE is not set")
endif()
if(NOT EXISTS "${BROWSER_EXT_SRC}/manifest.json")
    message(FATAL_ERROR "No manifest.json in ${BROWSER_EXT_SRC}")
endif()

# Nothing outside the extension source belongs in the package.
foreach(pat ".*" "*.orig" "*.rej" "*.map" "node_modules/*")
    file(GLOB_RECURSE _junk "${BROWSER_EXT_SRC}/${pat}")
    if(_junk)
        message(WARNING "Unexpected files in browser_ext: ${_junk}")
    endif()
endforeach()

file(REMOVE_RECURSE "${BROWSER_EXT_STAGE}")
file(COPY "${BROWSER_EXT_SRC}/" DESTINATION "${BROWSER_EXT_STAGE}"
    PATTERN "manifest*.json" EXCLUDE)
if(BROWSER_EXT_FIREFOX)
    set(_source_manifest manifest.firefox.json)
else()
    set(_source_manifest manifest.json)
endif()
configure_file("${BROWSER_EXT_SRC}/${_source_manifest}" "${BROWSER_EXT_STAGE}/manifest.json" COPYONLY)

set(_manifest "${BROWSER_EXT_STAGE}/manifest.json")
file(READ "${_manifest}" _json)

# --- manifest must parse -----------------------------------------------------
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
    string(JSON _name GET "${_json}" name)
    string(JSON _version GET "${_json}" version)
    string(JSON _mv GET "${_json}" manifest_version)
    message(STATUS "Browser extension: ${_name} v${_version} (manifest v${_mv})")
    if(NOT _mv EQUAL 3)
        message(FATAL_ERROR "Expected manifest_version 3, found ${_mv}")
    endif()
else()
    message(STATUS "CMake < 3.19: skipping JSON structure checks")
    set(_version "unknown")
endif()

# --- every referenced file must exist ---------------------------------------
# Matches any quoted value ending in a known asset extension. That covers
# service_worker, default_popup, options page, icons and content_scripts
# without hard-coding the manifest shape.
string(REGEX MATCHALL "\"[^\"]*\\.(js|html|css|png|svg)\"" _refs "${_json}")
list(REMOVE_DUPLICATES _refs)
set(_missing "")
foreach(_ref ${_refs})
    string(REGEX REPLACE "^\"(.*)\"$" "\\1" _path "${_ref}")
    if(NOT EXISTS "${BROWSER_EXT_STAGE}/${_path}")
        list(APPEND _missing "${_path}")
    endif()
endforeach()
if(_missing)
    message(FATAL_ERROR "manifest.json references missing files: ${_missing}")
endif()
message(STATUS "Browser extension: all referenced files present")

# --- extension id must match the one baked into the host --------------------
# Chrome silently refuses connectNative() when allowed_origins does not match
# the extension's real id, so a mismatch here is worth failing on. The id is
# derived from the manifest "key"; comparing the recorded id in
# src/browser_ext.c against the one written in browser_ext/README.md catches a
# key rotation where only one side was updated.
set(_c_file "${BROWSER_EXT_SRC}/../src/browser_ext.c")
set(_readme "${BROWSER_EXT_SRC}/README.md")
if(EXISTS "${_c_file}")
    file(READ "${_c_file}" _c_src)
    if(BROWSER_EXT_FIREFOX)
        string(REGEX MATCH "#define LUDO_FIREFOX_ID \"([^\"]+)\"" _m "${_c_src}")
        set(_firefox_id "${CMAKE_MATCH_1}")
        if(NOT _firefox_id)
            message(FATAL_ERROR "LUDO_FIREFOX_ID missing from src/browser_ext.c")
        endif()
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
            string(JSON _manifest_id GET "${_json}" browser_specific_settings gecko id)
            if(NOT _manifest_id STREQUAL _firefox_id)
                message(FATAL_ERROR "Firefox extension ID does not match LUDO_FIREFOX_ID")
            endif()
        else()
            string(FIND "${_json}" "\"${_firefox_id}\"" _id_at)
            if(_id_at LESS 0)
                message(FATAL_ERROR "Firefox extension ID does not match LUDO_FIREFOX_ID")
            endif()
        endif()
        message(STATUS "Firefox extension: pinned extension id ${_firefox_id}")
        message(STATUS "Firefox extension staged in ${BROWSER_EXT_STAGE}")
        return()
    endif()
    string(REGEX MATCH "#define LUDO_EXT_ID \"([a-p]+)\"" _m "${_c_src}")
    if(NOT _m)
        message(FATAL_ERROR "LUDO_EXT_ID not found in src/browser_ext.c")
    endif()
    set(_c_id "${CMAKE_MATCH_1}")

    if(EXISTS "${_readme}")
        file(READ "${_readme}" _md)
        # CMake regexes have no {n} repetition operator, so match the id
        # loosely and check the length by hand.
        string(REGEX MATCHALL "chrome-extension://[a-p]+/" _md_ids "${_md}")
        list(LENGTH _md_ids _md_count)
        if(_md_count EQUAL 0)
            message(WARNING
                "README.md does not document the extension id; "
                "a stale id there will not be caught.")
        endif()
        foreach(_hit ${_md_ids})
            string(REGEX REPLACE "chrome-extension://([a-p]+)/" "\\1" _md_id "${_hit}")
            string(LENGTH "${_md_id}" _md_len)
            if(NOT _md_len EQUAL 32)
                message(WARNING "README.md has a malformed extension id: ${_md_id}")
            elseif(NOT _md_id STREQUAL _c_id)
                message(FATAL_ERROR
                    "Extension id mismatch: src/browser_ext.c has ${_c_id} "
                    "but README.md mentions ${_md_id}. Update both together.")
            endif()
        endforeach()
    endif()

    # The manifest "key" is the source of truth for the id Chrome will assign.
    # Re-deriving it needs base64+SHA-256, which CMake cannot do, so verify the
    # key is present and non-empty instead of leaving its absence undetected.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
        string(JSON _key ERROR_VARIABLE _key_err GET "${_json}" key)
        if(_key_err OR NOT _key)
            message(FATAL_ERROR
                "manifest.json has no \"key\" field, so Chrome would assign a "
                "random extension id and connectNative() would be refused.")
        endif()
    endif()
    message(STATUS "Browser extension: pinned extension id ${_c_id}")
endif()

message(STATUS "Browser extension staged in ${BROWSER_EXT_STAGE}")
