# NX test fixtures

Synthetic archives only; none contains game data.

## `lichii_synthetic.nx`

SHA-256 `05c238808353d7b47d55adc45337868d61bccc7ae61d8fe741990e5e0ce19607`. One Switch 2 application
(`0100123456780000`): base snapshot 0, update snapshot 1 (version 1, a complete tree that replaces
`romfs/shadowed.bin` and adds `romfs/added.bin`) and add-on snapshot 2 (`0100123456781001`).
`romfs/big.bin` is 17 MiB + 12345 bytes of a repeating 1021-byte pattern, stored as 1 MiB Zstandard
blocks; `romfs/random.bin` (160 KiB + 77 bytes) is incompressible and stored RAW.

Built with the packer's synthetic NUP writer and nxconvert from nxformat `V1.0.0`
(`ddf67861b58ec2d9611e80930670601a65c4a9c4`):

```sh
cargo build --release   # in a crate depending on nxformat/packer, with src/main.rs below
./target/release/nupgen2 lichii.nup
nxconvert pack-nup lichii.nup lichii_synthetic.nx --platform switch2 --no-trail --compressed-chunk-kib 0
```

```rust
use nxformat_packer::import::synthetic_nup::*;

fn fill(seed: u64, n: usize) -> Vec<u8> {
    let mut x = seed;
    (0..n)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            (x >> 32) as u8
        })
        .collect()
}

fn main() {
    let app = 0x0100_1234_5678_0000u64;
    let a: Vec<String> = std::env::args().collect();
    let period = fill(0x9e37_79b9_7f4a_7c15, 1021);
    let big: Vec<u8> = (0..(17usize << 20) + 12345).map(|i| period[i % period.len()]).collect();
    let random = fill(0x2545_f491_4f6c_dd1d, 160 * 1024 + 77);
    let mut b = base(app);
    let romfs = b.romfs.as_mut().unwrap();
    romfs.push(Node::File("big.bin", big));
    romfs.push(Node::File("random.bin", random));
    let pk = vec![b, update(app, 1, 0), addon(app)];
    std::fs::write(&a[1], build(&pk, false)).unwrap();
}
```

## `standalone_update.nx`

SHA-256 `3093e8789a3e208f1725e033fc5b4d42784d2de0acd15ccfbd4b8f68e86741ba`. `lichii_synthetic.nx` with a
standalone update (snapshot type 3, version 131072, no display version) added from a bare update
folder. The folder is the synthetic packer's `update(0x0100123456780000, 2, 0)` ExeFS and RomFS,
written out as `exefs/` and `romfs/` by a small Rust program, and added with nxconvert from the
nxformat `V1.0.0` release (`c70daf6f`):

```sh
nxconvert add-tree standalone_update.nx update2 --platform switch2 --update-version 131072 --no-trail
```

## `standalone_only.nx`

SHA-256 `b242f3d2c0cc101b2d8ec18ce177048087e3b1ad41c143a68719a1d6044f8a51`. `standalone_update.nx`
without its base and version-1 update, leaving the standalone update 131072 and the add-on. Made with
nxconvert from the nxformat `V1.0.4` release:

```sh
nxconvert remove standalone_only.nx 38b78808dce66ad6d71d4b3d1de1799e9e8541f44a226eeb5a483657b7de2579 \
    a910a779a405daf6d10db01606e8da06335a9f09f3334a35e30b09e38d31cb41
```

## `native_updates.nx`

SHA-256 `92edb730afc6844f57e7503e6cfcd888208d186d55e4d61a45c379aadfe3011a`. A synthetic Switch 2
title (`0400ABCD00060000`) whose flat base snapshot holds only `data.bin`. Updates 65536 and 131072
depend on it and each holds an NSO loop, a native NPDM (main thread stack 0x5000 and 0x6000) and a
plaintext metadata NCA for `0400ABCD00060800` of its version. Written by
[`native_updates_nx.py`](native_updates_nx.py) (`python3 native_updates_nx.py native_updates.nx`);
`nxconvert verify` from nxformat `V1.0.4` accepts it.

## `two_programs_sole_update.nx`

SHA-256 `47bc5127bb1d7085ac0ba862b18ec063cda0a291ee1a9140bba510868f053d44`. One Switch 2 application
with two programs: program 0 (`0400ABCD00060000`) has only a base snapshot, program 1
(`0400ABCD00060001`) only a standalone tree update 65536 without dependencies. Both hold an NSO loop
and a native NPDM, the update under `exefs/`. Written by
`python3 native_updates_nx.py two_programs_sole_update.nx two-programs`; `nxconvert verify` from
nxformat `V1.0.4` accepts it.

## Program switch fixtures

Written by `native_updates_nx.py` (`python3 native_updates_nx.py <file> <shape> [mixed]`); none was
checked with `nxconvert verify`. Each program holds an NSO loop and a native NPDM. "Native" snapshots
contain plaintext program and application metadata NCAs, so the loader opens them as an NSP.

| File | Shape | SHA-256 | Contents |
|---|---|---|---|
| `mixed_prefix_programs.nx` | `mixed-tree` | `f6ba6d401e786ce2975b00150cca29dc74d5075e7df617e5cba31d67d7eb1580` | `two_programs_sole_update.nx` with program 0 `0100ABCD000A0000` and program 1 `0400ABCD000A0001` |
| `native_programs.nx` | `native-programs` | `90f1b9256ce2e5f992afb152f5da788b5c14a248ea6c46c6763cb8d71f76a243` | programs `0400ABCD000B0000`/`…0001`, each with its own native base snapshot |
| `native_programs_mixed.nx` | `native-programs mixed` | `9dc18618e6ba5405a8a114a79e44dcb7feb6b270ef6cc79cf9b56576c678852f` | the same with `0100ABCD000C0000` and `0400ABCD000C0001` |
| `single_native_programs.nx` | `single-native` | `cea73789feca4893680d17f892f7528122d19fcb904436515f6c86e581f4abee` | one catalog program `0400ABCD000D0000` whose only native snapshot also embeds `0400ABCD000D0001` |
| `single_native_programs_mixed.nx` | `single-native mixed` | `f8ea301193056cbdd0716c2cbc758449663e72e8ee60f29bcc29aede03dc724a` | the same with `0100ABCD000E0000` embedding `0400ABCD000E0001` |
| `two_platform_applications.nx` | `two-platforms` | `4cd052d6f049719b6148c96877a017f93a8fa0b14301ae61efc5028d215f1101` | an NX application `0100ABCD00100000` and a Switch 2 application `0400ABCD00100000` with a second program `0400ABCD00100001` (standalone tree) |

## Upstream conformance fixtures

Copied unchanged from nxformat `V1.0.0` `tests/fixtures/` (MIT, fab918); each file matches the
SHA-256 in upstream `fixture_index.json`. The expected result is upstream's.

| File | Expected | Upstream reason |
|---|---|---|
| minimal_valid.nx | accept | empty complete base snapshot |
| nested_vfs.nx | accept | root and child directory entries with independently addressable files |
| zstd_single.nx | accept | one independent Zstandard frame and full snapshot Build ID |
| shared_snapshots.nx | accept | two versioned complete roots share a tree, file and blocks |
| deleted_between_versions.nx | accept | later full tree omits a deleted file |
| multiple_programs.nx | accept | one app has two independent programs |
| localized_metadata_icons.nx | accept | localized title and separately addressable icon |
| jpeg_icon.nx | accept | on-demand JPEG icon retains its exact 285-byte synthetic JPEG payload |
| dlc_with_program.nx | accept | DLC may name a real source-provided executable Program ID |
| empty_files.nx | accept | zero-byte file has no block references |
| appended_generation.nx | accept | in-place edit: generation 1 tail after free space |
| interrupted_commit.nx | accept | torn newer slot falls back to generation 0; trailing residue ignored |
| lost_header_page_0.nx | accept | the other generation survives complete header-page damage |
| corrupted_manifest.nx | reject | Manifest digest mismatch |
| corrupted_hot_index.nx | reject | Hot-index checksum mismatch |
| truncated_archive.nx | reject | declared and actual archive lengths differ |
| invalid_offsets.nx | reject | Catalog out of bounds |
| invalid_path.nx | reject | unsafe path component |
| cyclic_directory.nx | reject | a directory Entry points back at the snapshot root |
| repeated_directory.nx | reject | two Entries of one snapshot reach the same directory |
| repeated_file.nx | reject | one File record appears at two paths of one snapshot |
| unknown_mandatory_feature.nx | reject | unknown required feature bit |
| truncated_header_area.nx | reject | file ends inside the second header page |
| slot_generation_conflict.nx | reject | both slots valid with generation 0 but different bytes |
| damaged_both_slots.nx | reject | no valid header slot |
| corrupted_block_payload.nx | reject_full_verify | RAW block differs from the original integrity digest |
| corrupted_orphan_block.nx | reject_full_verify | unreferenced physical block differs from its integrity digest |

## `home_menu_native_extras.nx`

SHA-256 `0b95de9226e5b28f7410ab68f4b0e74495f5a28077f12557728c06c1de41a0d6`. A synthetic Switch 2
title (`0400ABCD00050000`) with a flat base snapshot containing a native NPDM and an NSO loop.
The update snapshot depends on the base and contains only a plaintext metadata NCA for
`0400ABCD00050800`, version 65536. This exercises the packed NX loader's native extra publication
without encrypted content or console keys.
