# Source this file to get the repo-local toolchains on PATH:
#   . tools/env.sh            (bash/zsh)
# Sets up: uv (.sdk/bin), ESP-IDF (.sdk/esp-idf, tools in .sdk/espressif), cargo.
_HIDWARP_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
export HIDWARP_ROOT="$_HIDWARP_ROOT"
export PATH="$_HIDWARP_ROOT/.sdk/bin:$HOME/.cargo/bin:$PATH"
export IDF_PATH="$_HIDWARP_ROOT/.sdk/esp-idf"
export IDF_TOOLS_PATH="$_HIDWARP_ROOT/.sdk/espressif"
if [ -f "$IDF_PATH/export.sh" ] && [ -z "$HIDWARP_NO_IDF" ]; then
    . "$IDF_PATH/export.sh" >/dev/null
fi
unset _HIDWARP_ROOT
