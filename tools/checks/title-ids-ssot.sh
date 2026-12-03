#!/bin/sh
# Rule R3: Switch title-ID literals live only in src/common/title_ids.h; use Common::TitleId names.
# Skipped: src/tests, src/dynarmic, src/core/file_sys (system archive and content IDs).
hits=$(git grep -nP '0x0[14]00(?!0000)[0-9a-fA-F]{12}' -- src ':!src/common/title_ids.h' \
    ':!src/tests' ':!src/dynarmic' ':!src/core/file_sys')
if [ -n "$hits" ]; then
    echo "title-ids-ssot: title-ID literal outside src/common/title_ids.h, add a Common::TitleId name:" >&2
    echo "$hits" >&2
    exit 1
fi
