#!/bin/bash
# Puts the web page for flashing (web/) and the firmware in build/flash on the branch gh-pages, which GitHub Pages serves.
# Run tools/build.sh on a committed state and test the firmware first. "--dry" only fills build/site.
set -e
cd "$(dirname "$0")/.."
[ -z "$(git status --porcelain --ignore-submodules=none)" ] || { echo "there are uncommitted changes"; exit 1; }
hash=$(git rev-parse --short=7 HEAD)
grep -qa "$hash" build/flash/delta-visca-ip-gateway.bin || { echo "the firmware was not built from $hash"; exit 1; }
version="$(git log -1 --format=%cs) ($hash)"

rm -rf build/site && mkdir -p build/site
cp build/flash/{bootloader,partition-table,ota_data_initial,delta-visca-ip-gateway}.bin build/site/
for file in index.html manifest.json; do sed "s/@VERSION@/$version/" "web/$file" > "build/site/$file"; done
touch build/site/.nojekyll
echo "site: $version"
[ "$1" = --dry ] && exit

# a commit on top of the last published one, without touching the working tree
export GIT_INDEX_FILE="$PWD/build/site.index"
rm -f "$GIT_INDEX_FILE"
git --work-tree=build/site add -Af .
tree=$(git write-tree)
parent=$(git ls-remote origin refs/heads/gh-pages | cut -f1)
[ -z "$parent" ] || git fetch -q --no-recurse-submodules origin gh-pages
commit=$(git commit-tree "$tree" ${parent:+-p "$parent"} -m "Firmware $version")
git push --recurse-submodules=no origin "$commit:refs/heads/gh-pages"
