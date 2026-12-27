#!/bin/sh
# The release workflow pins this script to a single version.
# curl -fsSL https://download.manwise.dilate.co.ke/install.sh | sh
set -eu
export LC_ALL=C

fail() {
    printf 'manwise: %s\n' "$1" >&2
    exit 1
}

fetch() {
    curl -q -fsSL --proto '=https' --proto-redir '=https' --retry 2 \
        --connect-timeout 10 --max-time 120 --max-filesize 16777216 \
        -o "$stage/$1" "$base/$1" || fail "Could not download $1."
}

verify() {
    # Only look up the two names we selected. Never open paths from the manifest.
    expected=$(awk -v asset="$1" '
        $2 == asset {
            if (++count != 1 || NF != 2 || length($1) != 64 || $1 !~ /^[0-9a-f]+$/) exit 1
            print $1
        }
        END { if (count != 1) exit 1 }
    ' "$stage/SHA256SUMS") || fail "Missing or invalid checksum for $1."
    if command -v sha256sum >/dev/null; then
        actual=$(sha256sum < "$stage/$1")
    else
        actual=$(shasum -a 256 < "$stage/$1")
    fi
    [ "${actual%% *}" = "$expected" ] || fail "Checksum mismatch for $1."
}

# Read the entire function before starting work when piped into sh.
install_manwise() {
    version='@VERSION@'
    case "$(uname -s)" in
        Linux) ;;
        Darwin) fail 'On macOS, run brew install asheux/tap/manwise' ;;
        *) fail 'Use Linux or Ubuntu on Windows Subsystem for Linux.' ;;
    esac
    case "$(uname -m)" in
        x86_64|amd64) binary=manwise-linux-x86_64 ;;
        aarch64|arm64) binary=manwise-linux-aarch64 ;;
        *) fail 'This installer supports x86-64 and ARM64 Linux.' ;;
    esac
    printf '%s\n' "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' ||
        fail 'Use install.sh from a published release.'
    for tool in curl awk mktemp; do
        command -v "$tool" >/dev/null || fail "Install $tool first."
    done
    command -v sha256sum >/dev/null || command -v shasum >/dev/null || fail 'Install sha256sum first.'

    base="https://github.com/ArcX-Research/manwise/releases/download/v$version"
    prefix=${MANWISE_PREFIX:-"${HOME:?}/.local"}
    case "$prefix" in
        /*) ;;
        *) fail 'MANWISE_PREFIX must be an absolute path.' ;;
    esac
    mkdir -p "$prefix"
    stage=$(mktemp -d "$prefix/.manwise.XXXXXXXX")
    trap 'rm -rf "$stage"' EXIT
    trap 'exit 1' HUP INT TERM
    fetch SHA256SUMS
    fetch "$binary"
    fetch manwise.1
    verify "$binary"
    verify manwise.1

    chmod 755 "$stage/$binary"
    chmod 644 "$stage/manwise.1"
    installed=$("$stage/$binary" --version) || fail 'Cannot run this build. Check your Linux distribution and architecture.'
    [ "$installed" = "manwise $version" ] || fail 'The binary version does not match this release.'

    bin="$prefix/bin/manwise"
    page="$prefix/share/man/man1/manwise.1"
    mkdir -p "$prefix/bin" "$prefix/share/man/man1"
    if [ -d "$bin" ] || [ -d "$page" ]; then
        fail 'An install destination is a directory.'
    fi
    mv -f "$stage/manwise.1" "$page"
    mv -f "$stage/$binary" "$bin"
    printf 'Installed %s at %s\n' "$installed" "$bin"
    case ":$PATH:" in
        *":$prefix/bin:"*) printf 'Run manwise to begin.\n' ;;
        *) printf 'Add %s/bin to your PATH to run manwise.\n' "$prefix" ;;
    esac
    if ! command -v man >/dev/null; then
        printf 'Install man-db and manpages to read local manuals.\n' >&2
    fi
}

install_manwise
