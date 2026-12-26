#!/bin/sh
# The launcher's frame generation default by Apple GPU family, without starting Wine: on for every
# family today (measured on an M1 Pro, 26 Dec 2026: the street gave 10 to 12 rendered frames a second
# at gpu_ms 63 to 73 with it off and 12 to 15 at 65 to 81 with it on, so it stays on there too), and
# a value the caller sets wins and is marked explicit.
set -eu
cd "$(dirname "$0")/../../.."
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/tools/macos" "$root/target/metal"
cp tools/macos/play-main-mac.sh "$root/tools/macos/"
cat > "$root/tools/macos/winmac.sh" <<'STUB'
#!/bin/sh
printf '%s/%s\n' "${WINMAC_METALFX_FG-unset}" "${WINMAC_METALFX_FG_EXPLICIT-unset}"
STUB
chmod +x "$root/tools/macos/winmac.sh"
check() {
    expected=$1
    shift
    actual=$(env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin WINMAC_GPU=metal RAYS=0 "$@" sh "$root/tools/macos/play-main-mac.sh" test.exe 2>/dev/null)
    [ "$actual" = "$expected" ] || { echo "Expected $expected for '$*', got $actual" >&2; exit 1; }
}
for family in 1007 1008 1009 1010; do
    printf '#!/bin/sh\necho %s\n' "$family" > "$root/target/metal/gpu-family"
    chmod +x "$root/target/metal/gpu-family"
    # The launcher's own default: on, and not marked explicit (a saved settings.ini choice still wins).
    check '1/'
    # What the caller sets wins over the default and is marked explicit.
    check '1/1' WINMAC_METALFX_FG=1
    check '0/1' WINMAC_METALFX_FG=0
done
echo 'Frame generation family defaults passed'
