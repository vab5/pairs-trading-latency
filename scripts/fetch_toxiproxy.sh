#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS_DIR="$PROJECT_DIR/build/tools"
DEST="$TOOLS_DIR/toxiproxy-server"
VERSION="2.13.0"

case "$(uname -m)" in
  arm64)
    ASSET="toxiproxy-server-darwin-arm64"
    SHA256="21e5d0cbfc4af6e9967f617ee7a1645fa26181220fee3961630311a8de14705c"
    ;;
  x86_64)
    ASSET="toxiproxy-server-darwin-amd64"
    SHA256="d41cf6ce269a3ea113461e54139881f901955ed11dabb60861217b69a4c8176f"
    ;;
  *)
    echo "This helper downloads the macOS Toxiproxy server only." >&2
    exit 1
    ;;
esac

mkdir -p "$TOOLS_DIR"
URL="https://github.com/Shopify/toxiproxy/releases/download/v$VERSION/$ASSET"
curl --location --fail --silent --show-error "$URL" --output "$DEST"
printf '%s  %s\n' "$SHA256" "$DEST" | shasum -a 256 --check
chmod +x "$DEST"
"$DEST" -version
