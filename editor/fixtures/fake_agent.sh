#!/bin/sh
# Test agent for the SANG editor message box: edits only the candidate copy
# named by SANG_EDITOR_SCENE through 'sang scene edit', the same operations
# the editor itself uses. SANG_BIN may point at the built ./out/sang binary.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sang="${SANG_BIN:-$here/../../out/sang}"
[ -n "${SANG_EDITOR_SCENE:-}" ] || { echo "SANG_EDITOR_SCENE is not set" >&2; exit 2; }
[ -n "${SANG_EDITOR_REQUEST:-}" ] || { echo "SANG_EDITOR_REQUEST is not set" >&2; exit 2; }
"$sang" scene edit "$SANG_EDITOR_SCENE" \
  move-to cart_main 4.0 0.0 -1.5 \
  -- set cart_main yaw 30.0 \
  -- add light editor_lamp type=point position="(4.0, 3.0, -1.5)" color="(1.0, 0.82, 0.6)" intensity=9.0 range=11.0
