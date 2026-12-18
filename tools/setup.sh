#!/usr/bin/env bash
# Installs repo-local toolchains into .sdk/ (gitignored):
#   - uv (Python runner for repo scripts)
#   - ESP-IDF $IDF_VERSION with tools for esp32c6
# Re-running is safe; finished steps are skipped.
set -euo pipefail
IDF_VERSION="${IDF_VERSION:-v6.0.3}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$ROOT/.sdk"
mkdir -p "$SDK/bin"

if [ ! -x "$SDK/bin/uv" ]; then
    echo ">> installing uv"
    tag=$(curl -fsSL https://api.github.com/repos/astral-sh/uv/releases/latest \
          | python3 -c 'import sys,json;print(json.load(sys.stdin)["tag_name"])')
    tmp=$(mktemp -d)
    curl -fsSL -o "$tmp/uv.tgz" \
        "https://github.com/astral-sh/uv/releases/download/$tag/uv-x86_64-unknown-linux-gnu.tar.gz"
    tar -xzf "$tmp/uv.tgz" -C "$tmp"
    mv "$tmp"/uv-*/uv "$tmp"/uv-*/uvx "$SDK/bin/"
    rm -rf "$tmp"
fi

# ESP-IDF needs a Python with venv/ensurepip; use a uv-managed one, not the system's.
if [ ! -x "$SDK/bin/python3" ]; then
    echo ">> installing Python 3.12 via uv"
    UV_PYTHON_INSTALL_DIR="$SDK/python" "$SDK/bin/uv" python install 3.12
    py=$(UV_PYTHON_INSTALL_DIR="$SDK/python" "$SDK/bin/uv" python find 3.12)
    ln -sf "$py" "$SDK/bin/python3"
    ln -sf "$py" "$SDK/bin/python"
fi
export PATH="$SDK/bin:$PATH"

if [ ! -d "$SDK/esp-idf/.git" ]; then
    echo ">> cloning ESP-IDF $IDF_VERSION"
    git clone -q --depth 1 --branch "$IDF_VERSION" --recurse-submodules \
        --shallow-submodules https://github.com/espressif/esp-idf.git "$SDK/esp-idf"
fi

echo ">> installing ESP-IDF tools (esp32c6)"
IDF_TOOLS_PATH="$SDK/espressif" "$SDK/esp-idf/install.sh" esp32c6

echo ">> done. Run: . tools/env.sh"
