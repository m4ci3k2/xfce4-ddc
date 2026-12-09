#!/usr/bin/env bash
# Add .deb packages to a multi-suite apt repository in SITE_DIR (the gh-pages
# checkout), regenerate the indices of the given SUITE, sign them and refresh
# the public key and the landing page.
#
# Usage: SUITE=name update-apt-repo.sh SITE_DIR DEB...
#
# Each suite has its own pool (pool/SUITE/COMPONENT/x/PACKAGE/) and its own
# dists/SUITE/ tree, so a suite's Packages index only lists its own debs.
#
# Signing uses the first secret key in the current GNUPGHOME, or the key given
# in APT_SIGNING_FPR. Overridable env: SUITE, COMPONENT, ARCH, REPO_URL.
set -euo pipefail

SUITE="${SUITE:-bookworm}"
COMPONENT="${COMPONENT:-main}"
ARCH="${ARCH:-amd64}"
REPO_URL="${REPO_URL:-https://m4ci3k2.github.io/xfce4-ddc}"
PACKAGE="xfce4-ddc-plugin"

die() {
    echo "update-apt-repo: error: $*" >&2
    exit 1
}

[ "$#" -ge 2 ] || die "usage: $0 SITE_DIR DEB..."
SITE_DIR="$1"
shift
[ -d "$SITE_DIR" ] || die "site directory not found: $SITE_DIR"
[[ "$SUITE" =~ ^[a-z][a-z0-9-]*$ ]] || die "invalid suite name: $SUITE"

for tool in apt-ftparchive gpg gzip; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool not found: $tool"
done

# --- Input check (no site changes yet) ---------------------------------------
installable=()
for deb in "$@"; do
    name=$(basename "$deb")
    case "$name" in
        *.ddeb|*-dbgsym*) echo "Skipping debug package: $name"; continue ;;
    esac
    [ -f "$deb" ] || die "not a file: $deb"
    installable+=("$deb")
done
[ "${#installable[@]}" -gt 0 ] || die "no installable .deb files given"

# --- One-time migration from the pre-suite layout ----------------------------
# Older releases published everything to pool/main (bookworm only). Move it to
# pool/bookworm/main so each suite has its own pool. Runs for any SUITE; the
# bookworm index is regenerated on the next bookworm run.
if [ -d "$SITE_DIR/pool/main" ]; then
    [ ! -e "$SITE_DIR/pool/bookworm/main" ] \
        || die "both pool/main and pool/bookworm/main exist; resolve manually"
    mkdir -p "$SITE_DIR/pool/bookworm"
    mv "$SITE_DIR/pool/main" "$SITE_DIR/pool/bookworm/main"
    echo "Migrated pool/main -> pool/bookworm/main"
fi

# --- Signing key -------------------------------------------------------------
if [ -n "${APT_SIGNING_FPR:-}" ]; then
    FPR="$APT_SIGNING_FPR"
else
    FPR=$(gpg --batch --with-colons --list-secret-keys \
        | awk -F: '$1 == "fpr" { print $10; exit }')
fi
[ -n "$FPR" ] || die "no secret signing key found in GNUPGHOME"
echo "Signing with key $FPR"

# --- Pool --------------------------------------------------------------------
POOL_REL="pool/$SUITE/$COMPONENT/x/$PACKAGE"
mkdir -p "$SITE_DIR/$POOL_REL"

for deb in "${installable[@]}"; do
    name=$(basename "$deb")
    cp -f "$deb" "$SITE_DIR/$POOL_REL/$name"
    echo "Added $name to pool/$SUITE"
done

cd "$SITE_DIR"

# --- Packages index ----------------------------------------------------------
BIN_REL="dists/$SUITE/$COMPONENT/binary-$ARCH"
mkdir -p "$BIN_REL"
apt-ftparchive packages "pool/$SUITE" > "$BIN_REL/Packages"
gzip -9 -n -k -f "$BIN_REL/Packages"

# --- Release file ------------------------------------------------------------
# Drop stale signed files so apt-ftparchive does not hash them, and write the
# new Release outside dists/ so it is not hashed into itself.
rm -f "dists/$SUITE/Release" "dists/$SUITE/InRelease" "dists/$SUITE/Release.gpg"
RELEASE_TMP=$(mktemp ./.Release.XXXXXX)
apt-ftparchive \
    -o APT::FTPArchive::Release::Origin=xfce4-ddc \
    -o APT::FTPArchive::Release::Label=xfce4-ddc \
    -o APT::FTPArchive::Release::Suite="$SUITE" \
    -o APT::FTPArchive::Release::Codename="$SUITE" \
    -o APT::FTPArchive::Release::Architectures="$ARCH" \
    -o APT::FTPArchive::Release::Components="$COMPONENT" \
    -o APT::FTPArchive::Release::Description="xfce4-ddc packages" \
    release "dists/$SUITE" > "$RELEASE_TMP"
mv -f "$RELEASE_TMP" "dists/$SUITE/Release"

# --- Signatures --------------------------------------------------------------
gpg --batch --yes --pinentry-mode loopback --local-user "$FPR" \
    --clearsign -o "dists/$SUITE/InRelease" "dists/$SUITE/Release"
gpg --batch --yes --pinentry-mode loopback --local-user "$FPR" \
    --armor --detach-sign -o "dists/$SUITE/Release.gpg" "dists/$SUITE/Release"

# --- Public key --------------------------------------------------------------
gpg --batch --export "$FPR" > xfce4-ddc.gpg
gpg --batch --armor --export "$FPR" > xfce4-ddc.asc

# --- Site files --------------------------------------------------------------
# GitHub Pages must serve paths starting with underscores or dotfiles as-is.
touch .nojekyll

FPR_HUMAN=$(printf '%s' "$FPR" | sed -E 's/(.{4})/\1 /g; s/ $//')

# Human-readable description of each known suite.
suite_desc() {
    case "$1" in
        bookworm) echo "Debian 12 bookworm, Devuan 5 daedalus" ;;
        noble) echo "Ubuntu 24.04 noble, Linux Mint 22.x (including 22.3 zena)" ;;
        *) echo "$1" ;;
    esac
}

shopt -s nullglob

{
    cat <<EOF
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>xfce4-ddc apt repository</title>
<style>
  :root { color-scheme: light dark; }
  body { font-family: system-ui, sans-serif; max-width: 48rem; margin: 2rem auto; padding: 0 1rem; line-height: 1.5; }
  pre { overflow-x: auto; padding: .75rem 1rem; border-radius: 6px; background: rgba(127,127,127,.15); }
  code { font-family: ui-monospace, monospace; }
</style>
</head>
<body>
<h1>xfce4-ddc apt repository</h1>
<p>Debian packages for the xfce4-ddc-plugin panel plugin, signed with the key below.
Pick the suite that matches your distribution.</p>

<h2>Install</h2>
<pre><code>sudo curl -fsSLo /usr/share/keyrings/xfce4-ddc.gpg ${REPO_URL}/xfce4-ddc.gpg</code></pre>
<p>Add the sources line for your suite to <code>/etc/apt/sources.list.d/xfce4-ddc.list</code>:</p>
EOF
    for dist in dists/*/; do
        [ -d "$dist" ] || continue
        s=$(basename "$dist")
        printf '<h3>%s</h3>\n' "$s"
        printf '<p>%s</p>\n' "$(suite_desc "$s")"
        printf '<pre><code>echo "deb [signed-by=/usr/share/keyrings/xfce4-ddc.gpg] %s %s %s" | sudo tee /etc/apt/sources.list.d/xfce4-ddc.list</code></pre>\n' \
            "$REPO_URL" "$s" "$COMPONENT"
    done
    cat <<EOF
<pre><code>sudo apt update &amp;&amp; sudo apt install xfce4-ddc-plugin</code></pre>

<h2>Signing key</h2>
<p>Fingerprint: <code>${FPR_HUMAN}</code></p>
<p>Keys: <a href="xfce4-ddc.gpg">xfce4-ddc.gpg</a> (binary), <a href="xfce4-ddc.asc">xfce4-ddc.asc</a> (ASCII armored)</p>

<h2>Packages</h2>
EOF
    for pool_dir in pool/*/; do
        s=$(basename "$pool_dir")
        debs=("pool/$s/$COMPONENT/x/$PACKAGE"/*.deb)
        [ "${#debs[@]}" -gt 0 ] || continue
        printf '<h3>%s</h3>\n<ul>\n' "$s"
        for f in "${debs[@]}"; do
            printf '  <li><a href="%s">%s</a></li>\n' "$f" "$(basename "$f")"
        done
        printf '</ul>\n'
    done
    cat <<EOF
</body>
</html>
EOF
} > index.html

echo "Repository updated: $REPO_URL ($SUITE/$COMPONENT/$ARCH)"
