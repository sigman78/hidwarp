# Source this file to get the repo-local toolchains on PATH:
#   . tools/env.sh            (bash/zsh)
# Sets up: uv (.sdk/bin), ESP-IDF (.sdk/esp-idf, tools in .sdk/espressif), cargo.
_BLEKBD_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
export BLEKBD_ROOT="$_BLEKBD_ROOT"
export PATH="$_BLEKBD_ROOT/.sdk/bin:$HOME/.cargo/bin:$PATH"
export IDF_PATH="$_BLEKBD_ROOT/.sdk/esp-idf"
export IDF_TOOLS_PATH="$_BLEKBD_ROOT/.sdk/espressif"
if [ -f "$IDF_PATH/export.sh" ] && [ -z "$BLEKBD_NO_IDF" ]; then
    . "$IDF_PATH/export.sh" >/dev/null
fi
unset _BLEKBD_ROOT
