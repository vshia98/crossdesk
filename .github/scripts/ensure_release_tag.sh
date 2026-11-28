#!/usr/bin/env bash
set -euo pipefail

# The release name can include a build date absent from the triggering tag.
# Bind the published tag to the checkout used for the binaries.
ref="refs/tags/${1:?missing release tag}"
git check-ref-format "$ref"
existing=$(git ls-remote --refs origin "$ref")
if [[ -z "$existing" ]]; then
  git push origin "HEAD:$ref"
else
  git fetch --no-tags origin "$ref"
  if [[ $(git rev-parse 'FETCH_HEAD^{commit}') != "$(git rev-parse HEAD)" ]]; then
    echo "Release tag $ref already points to a different commit." >&2
    exit 1
  fi
fi
