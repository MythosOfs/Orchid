#!/bin/sh
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

set -eu
cd "$(dirname "$0")/.."
git diff --check
./hooks/pre-commit
python3 tools/comments.py check
python3 tools/comments_test.py
python3 tools/build-local_test.py
python3 tools/check_test_shortcut_test.py
