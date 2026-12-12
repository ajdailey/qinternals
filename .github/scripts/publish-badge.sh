#!/usr/bin/env bash
# Writes coverage.svg from the Cobertura report given as the argument and
# commits it as the only file on $BRANCH (default badges), creating the branch
# as an orphan when it is missing. Skips when the branch holds the badge of a
# newer commit, unless $GITHUB_SHA is the main head (a force push). Run from
# the repository root with GH_TOKEN allowed contents: write.
set -euo pipefail

branch="${BRANCH:-badges}"
repo="$GITHUB_REPOSITORY"
sha="$GITHUB_SHA"

percent=$(python3 scripts/coverage-badge.py coverage.svg "$@")

# Each badge commit's message ends with the main commit it measured.
parent=$(gh api "repos/$repo/git/ref/heads/$branch" --jq .object.sha 2>/dev/null) || parent=""
if [ -n "$parent" ]; then
    old=$(gh api "repos/$repo/git/commits/$parent" --jq .message | awk '{print $NF}')
    status=$(gh api "repos/$repo/compare/$old...$sha" --jq .status 2>/dev/null) || status=unknown
    head=$(gh api "repos/$repo/commits/main" --jq .sha)
    if [ "$status" != ahead ] && [ "$status" != identical ] && [ "$sha" != "$head" ]; then
        echo "::notice::$branch holds the badge for $old; $sha is not ahead of it (compare: $status) and not the main head. Not published."
        exit 0
    fi
fi

blob=$(gh api "repos/$repo/git/blobs" -f encoding=base64 -f content="$(base64 -w0 coverage.svg)" --jq .sha)
tree=$(gh api "repos/$repo/git/trees" -f "tree[][path]=coverage.svg" -f "tree[][mode]=100644" \
    -f "tree[][type]=blob" -f "tree[][sha]=$blob" --jq .sha)
# No parent on the first badge: an orphan commit.
commit=$(jq -n --arg m "Coverage $percent for $sha" --arg t "$tree" --arg p "$parent" \
    '{message: $m, tree: $t, parents: (if $p == "" then [] else [$p] end)}' \
    | gh api "repos/$repo/git/commits" --input - --jq .sha)
if [ -n "$parent" ]; then
    gh api -X PATCH "repos/$repo/git/refs/heads/$branch" -f sha="$commit" >/dev/null
else
    gh api -X POST "repos/$repo/git/refs" -f ref="refs/heads/$branch" -f sha="$commit" >/dev/null
fi
echo "Published coverage $percent for $sha on $branch"
