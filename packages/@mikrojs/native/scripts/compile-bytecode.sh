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

# Strip level: -s drops the source, -ss also drops the debug info (filename
# atom and line table of every function). Every module but mikro/env takes
# -ss, so a builtin frame in a stack trace reads `<null>:0:1`, with no module
# name or line number. mikro/env keeps -s because it reads `import.meta`:
# js_import_meta looks the module up through the running
# function's filename (JS_GetScriptOrModuleName), which -ss removes, and then
# throws "import.meta not supported in this context". A dynamic import() fails
# the same way ("no function filename for import()"), so a module that reads
# import.meta or calls import() must keep -s. The module name itself (-n, used
# by the loader and the native: import guard) is written either way.
case "$MODULE_NAME" in
    mikro/env) STRIP="-s" ;;
    *) STRIP="-ss" ;;
esac

# Compile with qjsc: ES module, custom name and script name.
# shellcheck disable=SC2086
"$QJSC" -m $STRIP -N "$SYMBOL_NAME" -n "$MODULE_NAME" $M_FLAGS -o "$OUTPUT" "$INPUT"
