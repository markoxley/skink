#!/bin/bash
# publish-release.sh — Upload the dist/ release artifacts to GitHub as
# release v$(cat version.txt). Use this when release.sh was run with
# --no-publish (or gh is unavailable).
#
# Usage:
#   1. Create a GitHub personal access token with repo scope:
#      https://github.com/settings/tokens
#   2. export GITHUB_TOKEN=<token>
#   3. bash publish-release.sh
set -euo pipefail

cd "$(dirname "$0")"
VERSION="$(cat version.txt)"
TAG="v${VERSION}"
REPO="markoxley/skink"

[[ -n "${GITHUB_TOKEN:-}" ]] || {
    echo "error: export GITHUB_TOKEN=<your-token> first" >&2
    echo "create one at https://github.com/settings/tokens (repo scope)" >&2
    exit 1
}

shopt -s nullglob
assets=(dist/skink-${VERSION}-*.tar.gz dist/skink-${VERSION}-*.tar.gz.sha256 \
        dist/skink-${VERSION}-*.zip dist/skink-${VERSION}-*.zip.sha256)
[[ ${#assets[@]} -gt 0 ]] || {
    echo "error: no artifacts for ${VERSION} found in dist/" >&2
    ls dist/ 2>/dev/null | head -5
    exit 1
}
echo "Uploading ${#assets[@]} artifacts for ${TAG}:"
printf '  %s\n' "${assets[@]}"

# Create the release (idempotent: reuse if it already exists).
auth=(-H "Authorization: token ${GITHUB_TOKEN}" -H "Accept: application/vnd.github+json")
existing=$(curl -fsSL "${auth[@]}" \
    "https://api.github.com/repos/${REPO}/releases/tags/${TAG}" 2>/dev/null \
    | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])' 2>/dev/null || true)

if [[ -z "$existing" ]]; then
    echo "Creating release ${TAG}..."
    payload=$(python3 -c "
import json
print(json.dumps({
    'tag_name': '${TAG}',
    'name': 'Skink ${VERSION}',
    'body': 'Skink ${VERSION} — see comp_error.md and the commit log for the full remediation details. Release binaries are portable across distros (OpenSSL 3 soname linkage, baseline CPU targeting).',
    'draft': False,
    'prerelease': False,
}))")
    existing=$(curl -fsSL -X POST "${auth[@]}" \
        -H "Content-Type: application/json" \
        -d "$payload" \
        "https://api.github.com/repos/${REPO}/releases" \
        | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
    echo "Created release id ${existing}"
else
    echo "Release ${TAG} already exists (id ${existing}) — uploading missing assets"
fi

# Upload each asset.
for asset in "${assets[@]}"; do
    name="$(basename "$asset")"
    echo "  uploading ${name}..."
    curl -fsSL -X POST "${auth[@]}" \
        -H "Content-Type: application/octet-stream" \
        --data-binary "@${asset}" \
        "https://uploads.github.com/repos/${REPO}/releases/${existing}/assets?name=${name}" \
        > /dev/null \
        || { echo "  warning: ${name} upload failed (may already exist)"; continue; }
done

echo ""
echo "Release ${TAG} published:"
echo "  https://github.com/${REPO}/releases/tag/${TAG}"
