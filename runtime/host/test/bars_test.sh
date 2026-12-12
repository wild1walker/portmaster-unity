#!/bin/sh
# UA_ASPECT's bars drawn in place where the EGL driver presents (test_bars.c: glbars.c's wrappers as Unity's calls,
# display.c's display_gpu_in_place and bars, read back) on Mesa llvmpipe's surfaceless platform, aarch64
# (ua-display-test, made by display_test.sh).
set -e
cd "$(dirname "$0")/../.."
SRC="host/test/test_bars.c host/glbars.c host/display.c host/display_sdl.c host/glpresent.c host/fbdev.c host/gldriver.c android/egl_glue.c android/native_window.c android/log_shim.c"
docker run --rm --platform linux/arm64 -v "$PWD":/w:ro -w /w -e SRC="$SRC" ua-display-test sh -c '
  set -e
  gcc -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -o /tmp/test_bars $SRC -lSDL2 -ldl -lpthread
  for k in 0 1 2; do EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 /tmp/test_bars $k; done'
