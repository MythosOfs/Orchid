# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Installs .git/hooks/pre-commit as a stub that runs the tracked hooks/pre-commit.
# A copy of an older stock hook (it carries the "against this repo's policy" message) is
# replaced by the stub; any other existing hook is left alone, and so is the tracked hook itself
# (core.hooksPath=hooks or a symlink to it; the stub would exec itself). Linked worktrees and
# core.hooksPath resolve through `git rev-parse --git-path hooks`.
# Script mode: cmake -DHOOK_SOURCE_DIR=<checkout> -P CMakeModules/InstallPreCommitHook.cmake

function(orchid_install_pre_commit_hook source_dir)
    find_package(Git QUIET)
    if(NOT GIT_FOUND OR NOT EXISTS ${source_dir}/hooks/pre-commit)
        return()
    endif()
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --show-toplevel --git-path hooks
        WORKING_DIRECTORY ${source_dir}
        OUTPUT_VARIABLE git_paths OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE git_result ERROR_QUIET)
    if(NOT git_result EQUAL 0)
        return()
    endif()
    string(REPLACE "\n" ";" git_paths "${git_paths}")
    list(GET git_paths 0 toplevel)
    list(GET git_paths 1 hooks_dir)
    file(REAL_PATH ${toplevel} toplevel)
    file(REAL_PATH ${source_dir} real_source_dir)
    if(NOT toplevel STREQUAL real_source_dir)
        return()
    endif()
    get_filename_component(hooks_dir ${hooks_dir} ABSOLUTE BASE_DIR ${source_dir})

    set(hook ${hooks_dir}/pre-commit)
    if(EXISTS ${hook})
        file(REAL_PATH ${hook} real_hook)
        if(real_hook STREQUAL "${real_source_dir}/hooks/pre-commit")
            return()
        endif()
    endif()
    set(stub "#!/bin/sh\nexec \"$(git rev-parse --show-toplevel)/hooks/pre-commit\" \"$@\"\n")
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
