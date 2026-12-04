# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Installs .git/hooks/pre-commit as a stub that runs the tracked hooks/pre-commit.
# Writes only below `git rev-parse --git-common-dir` (where hooks are copies, never tracked files):
# a missing hook gets the stub, a copy of an older stock hook (it carries the "against this repo's
# policy" message) is replaced by it. Any other hook, and every hook that resolves elsewhere
# (core.hooksPath or a symlink on some checkout's tracked hooks), is left alone with a notice.
# The stub refuses to run when it is itself the hook it would exec.
# Script mode: cmake -DHOOK_SOURCE_DIR=<checkout> -P CMakeModules/InstallPreCommitHook.cmake

function(orchid_install_pre_commit_hook source_dir)
    find_package(Git QUIET)
    if(NOT GIT_FOUND OR NOT EXISTS ${source_dir}/hooks/pre-commit)
        return()
    endif()
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --show-toplevel --git-path hooks --git-common-dir
        WORKING_DIRECTORY ${source_dir}
        OUTPUT_VARIABLE git_paths OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE git_result ERROR_QUIET)
    if(NOT git_result EQUAL 0)
        return()
    endif()
    string(REPLACE "\n" ";" git_paths "${git_paths}")
    list(GET git_paths 0 toplevel)
    list(GET git_paths 1 hooks_dir)
    list(GET git_paths 2 common_dir)
    file(REAL_PATH ${toplevel} toplevel)
    file(REAL_PATH ${source_dir} real_source_dir)
    if(NOT toplevel STREQUAL real_source_dir)
        return()
    endif()
    get_filename_component(hooks_dir ${hooks_dir} ABSOLUTE BASE_DIR ${source_dir})
    get_filename_component(common_dir ${common_dir} ABSOLUTE BASE_DIR ${source_dir})
    file(REAL_PATH ${common_dir} common_dir)

    set(hook ${hooks_dir}/pre-commit)
    if(EXISTS ${hook})
        file(REAL_PATH ${hook} target)
    else()
        file(REAL_PATH ${hooks_dir} target)
        set(target ${target}/pre-commit)
    endif()
    get_filename_component(target_dir ${target} DIRECTORY)
    execute_process(COMMAND ${GIT_EXECUTABLE} -C ${target_dir} ls-files --error-unmatch ${target}
        RESULT_VARIABLE untracked OUTPUT_QUIET ERROR_QUIET)
    string(FIND "${target}" "${common_dir}/" common_prefix)
    if(NOT common_prefix EQUAL 0 OR untracked EQUAL 0)
        message(STATUS "pre-commit hook ${hook} resolves to ${target}, not an untracked copy under ${common_dir}; left alone")
        return()
    endif()

    set(stub [=[#!/bin/sh
hook="$(git rev-parse --show-toplevel)/hooks/pre-commit"
if [ "$(realpath "$0")" = "$(realpath "$hook")" ]; then
    echo "pre-commit: $hook is this stub itself; restore the tracked hooks/pre-commit" >&2
    exit 1
fi
exec "$hook" "$@"
]=])
    if(EXISTS ${hook})
        file(READ ${hook} installed)
        if(installed STREQUAL stub OR NOT installed MATCHES "against this repo's policy")
            return()
        endif()
        message(STATUS "Replacing copied stock pre-commit hook with the hooks/pre-commit stub")
    else()
        message(STATUS "Installing pre-commit hook")
    endif()
    file(WRITE ${hook} "${stub}")
    file(CHMOD ${hook}
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
    orchid_install_pre_commit_hook(${HOOK_SOURCE_DIR})
endif()
