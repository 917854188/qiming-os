#!/bin/sh
# Add an SPDX license identifier to source files that lack one.
# Idempotent; run from the repository root:  sh tools/add-spdx.sh
set -eu

add_line() {
    file="$1"
    line="$2"
    if grep -q "SPDX-License-Identifier" "$file"; then
        return 0
    fi
    tmp="${file}.spdx.tmp"
    case "$file" in
        *.py|*.sh)
            if [ "$(head -c 2 "$file")" = "#!" ]; then
                { head -n 1 "$file"; printf '%s\n' "$line"; tail -n +2 "$file"; } > "$tmp"
            else
                { printf '%s\n' "$line"; cat "$file"; } > "$tmp"
            fi
            ;;
        *)
            { printf '%s\n' "$line"; cat "$file"; } > "$tmp"
            ;;
    esac
    mv "$tmp" "$file"
    echo "spdx: $file"
}

find boot kernel tools scripts -type f \( -name '*.c' -o -name '*.h' -o -name '*.asm' -o -name '*.py' -o -name '*.sh' -o -name '*.ld' \) | sort | while read -r f; do
    case "$f" in
        *.c|*.h|*.ld) add_line "$f" "/* SPDX-License-Identifier: GPL-2.0-only */" ;;
        *.asm)        add_line "$f" "; SPDX-License-Identifier: GPL-2.0-only" ;;
        *.py|*.sh)    add_line "$f" "# SPDX-License-Identifier: GPL-2.0-only" ;;
    esac
done
