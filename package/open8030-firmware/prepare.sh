#!/bin/sh
# prepare.sh <source> <cache> <python3> [<build python>]
#
# Open8030's build dependencies in <source>/.local, laid out as
# "./open8030 build --prepare" does for the parts "./open8030 image" uses:
# the Zephyr checkout at the pinned tag in a west workspace, the
# riscv64-zephyr-elf toolchain and a Python with requirements-build.txt
# (unless <build python> is given). Everything is pinned by Open8030's
# toolchain.json. Downloads stay in <cache> for the next build.
#
# Zephyr is a git checkout, not a tarball: Zephyr takes its version string
# from git describe and the source paths it records from the west
# workspace, so this layout gives the same image bytes as a build in
# Open8030's own checkout.
set -eu
unset GIT_DIR GIT_WORK_TREE # the checkouts below are found by their own .git

src=$1 cache=$2 python=$3 build_python=${4:-}
local=$src/.local

pin() {
	"$python" -c 'import json, sys
value = json.load(open(sys.argv[1]))
for key in sys.argv[2].split("."):
    value = value[key]
print(value)' "$src/toolchain.json" "$1"
}

tag=$(pin zephyr_tag)
commit=$(pin zephyr_commit)
mkdir -p "$cache" "$local"

# Zephyr: a shallow bare clone of the tag in the cache, checked out here.
mirror=$cache/zephyr-$tag.git
if [ ! -d "$mirror" ]; then
	rm -rf "$mirror.tmp"
	git clone --quiet --bare --depth 1 --branch "$tag" \
		https://github.com/zephyrproject-rtos/zephyr.git "$mirror.tmp"
	mv "$mirror.tmp" "$mirror"
fi
if [ ! -d "$local/zephyr/.git" ]; then
	rm -rf "$local/zephyr"
	git -c advice.detachedHead=false clone --quiet --no-local --branch "$tag" "$mirror" "$local/zephyr"
fi
got=$(git -C "$local/zephyr" rev-parse HEAD)
if [ "$got" != "$commit" ]; then
	echo "open8030-firmware: Zephyr $tag is $got, Open8030 pins $commit" >&2
	exit 1
fi
mkdir -p "$local/.west"
printf '[manifest]\npath = zephyr\nfile = west.yml\n' > "$local/.west/config"

# The toolchain, checked against Open8030's sha256, in tools/riscv64-zephyr-elf
# (the name "./open8030 image" takes its tools' prefix from).
archive=$(pin riscv_toolchain.archive)
sha256=$(pin riscv_toolchain.sha256)
directory=riscv64-zephyr-elf
if [ ! -f "$cache/$archive" ]; then
	wget --quiet -O "$cache/$archive.tmp" "$(pin riscv_toolchain.url)"
	mv "$cache/$archive.tmp" "$cache/$archive"
fi
if ! echo "$sha256  $cache/$archive" | sha256sum -c --quiet -; then
	echo "open8030-firmware: $cache/$archive is not the toolchain Open8030 pins" >&2
	exit 1
fi
if [ ! -d "$local/tools/$directory" ]; then
	rm -rf "$local/tools/$directory.tmp"
	mkdir -p "$local/tools/$directory.tmp"
	xzcat "$cache/$archive" | tar -x --strip-components=1 -C "$local/tools/$directory.tmp" -f -
	mv "$local/tools/$directory.tmp" "$local/tools/$directory"
fi

# The Python, unless one was given.
if [ -z "$build_python" ]; then
	[ -x "$local/zephyr-venv/bin/python" ] || "$python" -m venv "$local/zephyr-venv"
	PIP_CACHE_DIR=$cache/pip "$local/zephyr-venv/bin/python" -m pip install --quiet \
		--disable-pip-version-check -r "$src/requirements-build.txt"
fi
