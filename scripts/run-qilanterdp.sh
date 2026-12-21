#!/bin/bash
# Wrapper script to run QilanteRDP with proper library paths

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

# Set library path
export LD_LIBRARY_PATH="$HOME/.local/freerdp/lib:$LD_LIBRARY_PATH"

# Run the binary
exec "$PROJECT_DIR/build/qilanterdp" "$@"