#!/bin/sh
# Compile a bundled JS module to a C bytecode header using qjsc.
#
# Usage: compile-bytecode.sh <qjsc> <input.js> <output.h> <module_name> <symbol_name>
#
# Reads <input>.externals for external module declarations.

set -e

QJSC="$1"
INPUT="$2"
OUTPUT="$3"
MODULE_NAME="$4"
SYMBOL_NAME="$5"

EXTERNALS_FILE="${INPUT%.js}.externals"

# Build -M flags for external modules
M_FLAGS=""
if [ -f "$EXTERNALS_FILE" ]; then
    while IFS= read -r ext || [ -n "$ext" ]; do
        [ -n "$ext" ] && M_FLAGS="$M_FLAGS -M $ext"
    done < "$EXTERNALS_FILE"
fi

# -ss drops the source and the debug info (filename atom and line table of
# every function), so a builtin frame in a stack trace reads `<null>:0:1`. It
# also breaks `import.meta` and `import()`, which find their module through the
# function filename: a builtin that needs either must compile with -s, chosen
# here per $MODULE_NAME. The module name itself (-n, used by the loader and the
# native: import guard) is written either way.

# Compile with qjsc: ES module, custom name and script name.
# shellcheck disable=SC2086
"$QJSC" -m -ss -N "$SYMBOL_NAME" -n "$MODULE_NAME" $M_FLAGS -o "$OUTPUT" "$INPUT"
