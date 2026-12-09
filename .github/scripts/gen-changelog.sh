#!/usr/bin/env bash
# Derive the package version from git tags/history and regenerate
# debian/changelog (and meson.build's upstream version) in place.
# Run from the repository root. Dependency-free (does not use dch).
set -euo pipefail

CONTROL=debian/control
CHANGELOG=debian/changelog
MESON=meson.build
TAG_PATTERN='v[0-9]*'
VERSION_RE='^[0-9][A-Za-z0-9.+~]*$'

die() {
    echo "gen-changelog: error: $*" >&2
    exit 1
}

# --- Package name and maintainer from debian/control -----------------------
SOURCE=$(sed -n 's/^Source:[[:space:]]*//p' "$CONTROL" | head -n1)
[ -n "$SOURCE" ] || die "no Source: field in $CONTROL"

MAINT_LINE=$(sed -n 's/^Maintainer:[[:space:]]*//p' "$CONTROL" | head -n1)
[ -n "$MAINT_LINE" ] || die "no Maintainer: field in $CONTROL"
case "$MAINT_LINE" in
    *"<"*">"*) ;;
    *) die "Maintainer field has no <email>: $MAINT_LINE" ;;
esac
MAINT_NAME=$(printf '%s\n' "$MAINT_LINE" | sed -E 's/[[:space:]]*<.*$//')
MAINT_EMAIL=$(printf '%s\n' "$MAINT_LINE" | sed -E 's/^.*<([^>]*)>.*$/\1/')
export DEBFULLNAME="$MAINT_NAME"
export DEBEMAIL="$MAINT_EMAIL"

# --- Version ----------------------------------------------------------------
SHORT_SHA=$(git rev-parse --short=7 HEAD)
IS_TAG_BUILD=0
LAST=""

if [ "${GITHUB_REF_TYPE:-}" = "tag" ] && [[ "${GITHUB_REF_NAME:-}" =~ ^v[0-9] ]]; then
    IS_TAG_BUILD=1
    VERSION="${GITHUB_REF_NAME#v}"
    PREV=$(git describe --tags --abbrev=0 --match "$TAG_PATTERN" HEAD^ 2>/dev/null || true)
    if [ -n "$PREV" ]; then
        RANGE="$PREV..HEAD"
    else
        RANGE="HEAD"
    fi
else
    LAST=$(git describe --tags --abbrev=0 --match "$TAG_PATTERN" 2>/dev/null || true)
    if [ -n "$LAST" ]; then
        base="${LAST#v}"
        count=$(git rev-list --count "$LAST..HEAD")
        VERSION="${base}+git${count}.${SHORT_SHA}"
        RANGE="$LAST..HEAD"
    else
        base=$(sed -n "s/^[[:space:]]*version:[[:space:]]*'\([^']*\)'.*/\1/p" "$MESON" | head -n1)
        [ -n "$base" ] || die "could not read version from $MESON"
        count=$(git rev-list --count HEAD)
        VERSION="${base}~git${count}.${SHORT_SHA}"
        RANGE="HEAD"
    fi
fi

# Optional distro suffix, e.g. ~deb12 or ~ubuntu24.04, appended last.
VERSION_SUFFIX="${VERSION_SUFFIX:-}"
if [ -n "$VERSION_SUFFIX" ]; then
    [[ "$VERSION_SUFFIX" =~ ^[~+][A-Za-z0-9.]+$ ]] || die "invalid VERSION_SUFFIX '$VERSION_SUFFIX'"
    VERSION="${VERSION}${VERSION_SUFFIX}"
fi

[[ "$VERSION" =~ $VERSION_RE ]] || die "invalid version '$VERSION'"

# Changelog distribution (suite name), default unstable.
DISTRIBUTION="${DISTRIBUTION:-unstable}"
[[ "$DISTRIBUTION" =~ ^[a-z][a-z0-9-]*$ ]] || die "invalid DISTRIBUTION '$DISTRIBUTION'"

# --- Changelog entries ------------------------------------------------------
LOG=$(git log --no-merges --format='%s' "$RANGE")
ENTRIES=()
while IFS= read -r line; do
    [ -n "$line" ] && ENTRIES+=("$line")
done <<< "$LOG"

if [ "${#ENTRIES[@]}" -eq 0 ]; then
    if [ "$IS_TAG_BUILD" -eq 0 ] && [ -z "$LAST" ] && [ "$RANGE" = "HEAD" ]; then
        ENTRIES=("Automated build.")
    else
        ENTRIES=("No changes since previous release.")
    fi
fi

# Reproducible timestamp: date of the HEAD commit.
DATE=$(date -R -d "@$(git log -1 --format=%ct HEAD)")

{
    printf '%s (%s) %s; urgency=medium\n\n' "$SOURCE" "$VERSION" "$DISTRIBUTION"
    for entry in "${ENTRIES[@]}"; do
        printf '  * %s\n' "$entry"
    done
    printf '\n -- %s <%s>  %s\n' "$MAINT_NAME" "$MAINT_EMAIL" "$DATE"
} > "$CHANGELOG"

# --- Keep meson.build's upstream version in line with the package version ---
UPSTREAM="${VERSION%%[+~]*}"
sed -i -E "s/^([[:space:]]*version:[[:space:]]*')[^']*'/\1${UPSTREAM}'/" "$MESON"
grep -q "version: '${UPSTREAM}'" "$MESON" || die "failed to update version in $MESON"

# --- Output -----------------------------------------------------------------
echo "Version: $VERSION"
echo "Changelog ($CHANGELOG):"
cat "$CHANGELOG"

if [ -n "${GITHUB_OUTPUT:-}" ]; then
    echo "version=$VERSION" >> "$GITHUB_OUTPUT"
fi
