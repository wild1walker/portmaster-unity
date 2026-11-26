#!/bin/bash
# rs.sh <worktree> <command...>: runs a command in the arm64 Rust image (ua-rust: Rust 1.88, the
# aarch64 musl target, Unity's class database at $PMU_TPK: setup-rs/docker)
# in <worktree>/setup-rs. Builds go to /target/<worktree's name> in a Docker volume (RS_TARGET_VOLUME,
# default pmu-target) and the crate cache to another (RS_CARGO_VOLUME, default pmu-cargo): Docker's
# bind mounts of the host's disks are slow, and broke incremental builds (which stay off).
# RS_ROOT (required) is the folder of the shared setup (env.sh); RS_MOUNTS adds -v mounts (test data,
# scratch: volumes or read-only host folders). RS_IMAGE and RS_PLATFORM name another image and its
# platform (default ua-rust, linux/arm64; build_pmu.sh: ua-rust-cross, linux/amd64 on x86-64 hosts).
# The golden files' switches (PMU_CHECK_BLESS, PMU_PORT_BLESS, PMU_CONVERT_BLESS) are passed in: they write
# tests/golden/*.txt again inside the container (docs/rust-setup.md).
set -euo pipefail
wt=$(cd "$1" && pwd); shift
: "${RS_ROOT:?set RS_ROOT (source the shared env.sh)}"
tgt=/target/$(basename "$wt")
mounts=(-v "$wt:$wt" -v "${RS_TARGET_VOLUME:-pmu-target}:/target" -v "${RS_CARGO_VOLUME:-pmu-cargo}:/opt/cargo/registry")
for m in ${RS_MOUNTS:-}; do mounts+=(-v "$m"); done
exec docker run --rm --pull=never --platform "${RS_PLATFORM:-linux/arm64}" --memory "${RS_MEM:-1g}" "${mounts[@]}" \
  -e CARGO_TARGET_DIR="$tgt" -e CARGO_INCREMENTAL=0 -e CARGO_BUILD_JOBS="${RS_JOBS:-2}" -e PMU_TEST_DATA="${PMU_TEST_DATA:-}" \
  -e PMU_SCRATCH="${PMU_SCRATCH:-}" -e PMU_CHECK_BLESS="${PMU_CHECK_BLESS:-}" -e PMU_PORT_BLESS="${PMU_PORT_BLESS:-}" \
  -e PMU_CONVERT_BLESS="${PMU_CONVERT_BLESS:-}" -w "$wt/setup-rs" "${RS_IMAGE:-ua-rust}" "$@"
