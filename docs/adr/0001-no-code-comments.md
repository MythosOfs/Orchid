# 0001. No code comments in src/

Status: accepted, 2026-11-20.

## Context

`src/` held about 38,600 comment-only lines and 9,900 trailing comments (2026-11-20, `python3 tools/comments.py stats`). Many repeated the code, some described code that has since changed, and some let a hack stand with a note instead of a fix. The decisions worth keeping were scattered across headers where nobody looks for them.

## Consequences

- Stripping upstream-derived files makes later cherry-picks from those projects conflict on comment lines. Sections shared with an active upstream go last.
- First section done: the Orchid-own `nx2*` files (409 comment blocks: 269 decision records into ADRs 0002-0007, 117 tautologies, 3 stale, 20 excuses filed as #187-#192).
