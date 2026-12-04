#!/bin/sh
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

set -eu
cd "$(dirname "$0")/.."
if [ "$#" -gt 0 ]; then
    exec python3 -B tools/code-policy.py "$@"
fi
git -c core.whitespace=tab-in-indent,trailing-space diff --check
./hooks/pre-commit
python3 tools/comments.py check
python3 -B tools/code-policy.py
python3 tools/comments_test.py
python3 -B tools/code-policy_test.py
python3 tools/build-local_test.py
python3 tools/check_test_shortcut_test.py
python3 tools/pre-commit-install_test.py
