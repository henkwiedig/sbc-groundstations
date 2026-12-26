#!/bin/sh
set -o pipefail

# ══════════════════════════════════════════════════════════════════════════════
# Configuration
# ══════════════════════════════════════════════════════════════════════════════

REMOTE_IP="${REMOTE_IP:-10.5.0.10}"
AIR_FIRMWARE_TYPE="${AIR_FIRMWARE_TYPE:-wfb}"
SSH_PASS="12345"
CACHE_DIR="/tmp/gsmenu_cache"
CACHE_TTL=10 # seconds
MAJESTIC_YAML="/etc/majestic.yaml"
WFB_YAML="/etc/wfb.yaml"
ALINK_CONF="/etc/alink.conf"
AALINK_CONF="/etc/aalink.conf"
TXPROFILES_CONF="/etc/txprofiles.conf"

# ══════════════════════════════════════════════════════════════════════════════
# SSH / SCP setup
# ══════════════════════════════════════════════════════════════════════════════

SSH="timeout -k 1 11 sshpass -p $SSH_PASS ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=10 -o ControlMaster=auto -o ControlPath=/run/ssh_control:%h:%p:%r -o ControlPersist=15s -o ServerAliveInterval=3 -o ServerAliveCountMax=2 root@$REMOTE_IP"
SCP="timeout -k 1 11 sshpass -p $SSH_PASS scp -O -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=10 -o ControlMaster=auto -o ControlPath=/run/ssh_control:%h:%p:%r -o ControlPersist=15s -o ServerAliveInterval=3 -o ServerAliveCountMax=2"

# ══════════════════════════════════════════════════════════════════════════════
# Helper functions
# ══════════════════════════════════════════════════════════════════════════════

mkdir -p "$CACHE_DIR"

# Emit the record separator followed by allowed values (for dropdowns/sliders).
# Called after the current value has been printed.
#   emit_values "1\n20\n25\n30"        – static list / range
#   emit_values_cmd <command> [args]   – dynamic values from a command
# A dropdown option may carry a tip after \x1f: the menu shows it in a small card
# beside the option while it is selected in the list (write % as %%):
#   emit_values "raw\nboth\x1fNeeds a fast SD card"
emit_values()     { printf '\x1e'"$1"; }
emit_values_cmd() { printf '\x1e'; "$@"; }

# The OSD is PixelPilot's own MSP renderer when osd.json has the msposd surface
# widget switched off (the BetaFPV VR04's post-build does that); everywhere else
# it is msposd.
builtin_msp_osd() { grep -q '"type": "---ExternalSurfaceWidget"' /etc/pixelpilot/osd.json 2>/dev/null; }

# Artosyn AR9311 grounds (BetaFPV VR04 / P1 VRX, SinYine VRX): the menu offers
# the DVR re-encoder only what holds up there -- H.264 (its H.265 is not reliable
# at the goggles' 500 MHz codec clock: coloured specks that drift until the next
# keyframe; add h265 to the list below to have it anyway) at up to 20 Mbit/s
# (more takes codec time and memory from the live picture, and the link rarely
# carries more than 20 Mbit/s to begin with). 30 and 60 fps: at 60 the live
# picture keeps up too, but while the menu is open during a recording its
# latency rises to ~160 ms. A bitrate set in /etc/default/pixelpilot by hand is
# shown and still used.
artosyn_ground() { grep -q artosyn /proc/device-tree/compatible 2>/dev/null; }

# Timezone (System -> Date & Time): /etc/localtime links into the zoneinfo
# tree (BR2_TARGET_TZ_INFO); glibc re-reads it, so running apps follow. The
# RTC and the kernel stay UTC.
ZONEINFO=/usr/share/zoneinfo
tz_current() {
    local z
    z=$(readlink /etc/localtime 2>/dev/null)
    z=${z#*zoneinfo/}
    if [ -n "$z" ] && [ -f "$ZONEINFO/$z" ]; then echo "$z"; else echo "Etc/UTC"; fi
}
tz_regions() {
    local r
    for r in Africa America Antarctica Asia Atlantic Australia Europe Indian Pacific Etc; do
        [ -d "$ZONEINFO/$r" ] && echo "$r"
    done
}
tz_cities() { (cd "$ZONEINFO/$1" 2>/dev/null && find . -type f | sed 's|^\./||' | sort); }
tz_set() {
    [ -f "$ZONEINFO/$1" ] || return 1
    ln -sf "$ZONEINFO/$1" /etc/localtime
    echo "$1" > /etc/timezone
}

# Refresh cached config files from the air unit (10s TTL)
refresh_cache() {
    local current_time=$(date +%s)
    local last_refresh=$((current_time - CACHE_TTL))

    if [[ ! -f "$CACHE_DIR/last_refresh" ]] || [[ $(cat "$CACHE_DIR/last_refresh") -lt $last_refresh ]]; then
        files="$MAJESTIC_YAML $WFB_YAML $ALINK_CONF $TXPROFILES_CONF $AALINK_CONF"
        $SSH "tar cf - $files" 2>/dev/null | tar xf - --strip-components 1 -C /tmp/gsmenu_cache/ 2>/dev/null
        $SSH "find /etc/sensors/ -type f -name \"*\$(ipcinfo -s)*.bin\"" | sed 's/^\/etc\/sensors\///' | sed 's/\.bin$//' > /tmp/gsmenu_cache/sensor.txt
        echo "$current_time" > "$CACHE_DIR/last_refresh"
    fi
}

get_majestic_value() {
    local key="$1"
    yaml-cli -i "$CACHE_DIR/majestic.yaml" -g "$key" 2>/dev/null
}

get_wfb_value() {
    local key="$1"
    yaml-cli -i "$CACHE_DIR/wfb.yaml" -g "$key" 2>/dev/null
}

get_alink_value() {
    local key="$1"
    grep $key= "$CACHE_DIR/alink.conf" | cut -d "=" -f 2 2>/dev/null
}

get_aalink_value() {
    local key="$1"
    grep ^$key= "$CACHE_DIR/aalink.conf" | cut -d "=" -f 2 2>/dev/null
}

# Turning WiFi on ends the ELRS backpack, which has the same chip (VRX Pro).
wifi_from_backpack() {
    if [ -x /etc/init.d/S99backpack ] && [ "$(/etc/init.d/S99backpack enabled)" = 1 ]; then
        /etc/init.d/S99backpack release
    fi
}

# Caddx VRX Pro: the onboard RTL8188FTV ships without an antenna (the stock
# firmware never uses it). Until the user confirms a retrofitted antenna, don't
# let gsmenu make it transmit: no scan (probe requests), no connect, no
# hotspot, no ELRS backpack. The confirmation is the file below -- created by picking the virtual
# network WIFI_ACK_SSID in the Networks list and entering YES, or by hand.
# Every other build: wifi_antenna_blocked is always false.
WIFI_ACK=/etc/gs-wifi-antenna-ack
WIFI_ACK_SSID="Antenna fitted? Enter YES"
wifi_antenna_blocked() {
    grep -q '^BR2_DEFCONFIG=.*/caddx_vrxpro_defconfig"' /etc/default/br-config 2>/dev/null && [ ! -f "$WIFI_ACK" ]
}
wifi_antenna_refuse() {
    echo "The onboard WiFi ships without an antenna. Retrofit one, then confirm it: WiFi > Networks > \"$WIFI_ACK_SSID\"."
    exit 1
}

# Helper: list available wifi channels (used by air and gs)
list_wifi_channels() {
    iw list | grep MHz | grep -v disabled | grep -v "radar detection" | grep \* | tr -d '[]' | awk '{print $4 " (" $2 " " $3 ")"}' | grep '^[1-9]' | sort -n | uniq | head -c -1
}

# Remove the network stanza for <ssid> from wpa_supplicant.conf (no-op if absent).
wpa_conf_remove_network() {
    local ssid="$1"
    local conf="/etc/wpa_supplicant.conf"
    local tmpfile
    [ -f "$conf" ] || return 0
    tmpfile=$(mktemp)
    awk -v ssid="$ssid" '
        /network=\{/ { in_block=1; block="" }
        in_block { block = block $0 "\n" }
        in_block && /\}/ {
            if (index(block, "ssid=\"" ssid "\"") == 0)
                printf "%s", block
            in_block=0; block=""
            next
        }
        !in_block { print }
    ' "$conf" > "$tmpfile"
    mv "$tmpfile" "$conf"
}

# Add or update a network stanza in wpa_supplicant.conf.
# Usage: wpa_conf_update_network <ssid> <psk>  (psk may be empty for open networks)
wpa_conf_update_network() {
    local ssid="$1"
    local psk="$2"
    local conf="/etc/wpa_supplicant.conf"

    # Drop any existing stanza for this SSID, then append the updated one
    wpa_conf_remove_network "$ssid"

    if [ -z "$psk" ]; then
        printf 'network={\n    ssid="%s"\n    key_mgmt=NONE\n}\n' "$ssid" >> "$conf"
    else
        printf 'network={\n    ssid="%s"\n    psk="%s"\n}\n' "$ssid" "$psk" >> "$conf"
    fi
}

send_cmd() {
    echo "$1" | nc -w 11 $REMOTE_IP 12355
}

# waybeam_venc's REST API (Artosyn mode, air unit at $REMOTE_IP:80 over the
# ar8030 ar_net0 TUN bridge). Protocol confirmed live against a running unit
# (see web/dashboard.html's own "API Reference" tab in OpenIPC/waybeam_venc):
#   GET /api/v1/get?<key>       -> {"ok":true,"data":{"field":"<key>","value":<v>}}
#   GET /api/v1/set?<key>=<val> -> {"ok":true,"data":{"field":"<key>","value":<v>,"reinit_pending":bool}}
# <key> is the dotted camelCase path into /api/v1/config's "config" object
# (e.g. "video0.bitrate", "isp.sensorBin"), NOT the snake_case name
# /api/v1/capabilities itself uses to describe the same field.
WAYBEAM_TIMEOUT=5

get_waybeam_value() {
    local key="$1"
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/get?$key" 2>/dev/null \
        | jq -r '.data.value // empty' 2>/dev/null
}

set_waybeam_value() {
    local key="$1" val="$2" enc
    enc=$(jq -rn --arg v "$val" '$v|@uri')
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/set?${key}=${enc}" >/dev/null 2>&1
}

# video0.stripBalance (waybeam 0.100+, AR9311 strips only): the share in % of
# the quality gap between the strips that the bitrate closes. It evens out the
# seam between the strips at the cost of latency (bits move into the strip
# sent last), restarts waybeam when set, and is a developer row. Other air
# units, and older waybeam, have none: empty, shown as n/a.
waybeam_strip_balance() {
    [ "$(waybeam_backend)" = "ar9311" ] && get_waybeam_value video0.stripBalance
}

# video0.refreshStyle (waybeam 0.102+, AR9311 only): how the resilience
# preset's intra refresh renews the picture. classic = the firmware's band of
# intra rows; rows / scattered = the wave5 refresh map (builder kernel patch
# 0013), coded finer and clean after one pass; scattered is for tests. Restarts
# waybeam when set; a developer row. Other air units and older waybeam: n/a.
waybeam_refresh_style() {
    [ "$(waybeam_backend)" = "ar9311" ] && get_waybeam_value video0.refreshStyle
}

# Focus mode (waybeam fpv.roi*): the centre of the picture keeps more detail,
# the edges less. The air's ar8030-transport-tx switches it on below its -F
# rate through fpv.roiEnabled (live; P1 and Ascent run -F 3000). Its strength,
# fpv.roiQp, is this developer switch: 0 leaves the picture alone on every
# backend (no regions on CV610, no map offsets and no rate factor on the
# AR9311), WAYBEAM_FOCUS_QP (waybeam's own default) is on. /set saves it, so
# it holds across reboots. Empty where the air has no focus mode: a waybeam
# before 0.103.0 on a P1, or a P1 kernel without the focus offsets (wave5
# patch 0014) -- /api/v1/capabilities says so, /get would still answer.
WAYBEAM_FOCUS_QP=-20

waybeam_focus() {
    local qp
    [ "$(curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/capabilities" 2>/dev/null \
        | jq -r '.data.fields["fpv.roi_qp"].supported // false' 2>/dev/null)" = "true" ] || return 0
    qp=$(get_waybeam_value fpv.roiQp)
    case "$qp" in
        "") ;;
        0)  echo 0 ;;
        *)  echo 1 ;;
    esac
}

set_waybeam_focus() {
    local qp=0
    case "$1" in
        on|true|1|yes) qp=$WAYBEAM_FOCUS_QP ;;
    esac
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/set?fpv.roiQp=${qp}" 2>/dev/null \
        | jq -e '.ok == true' >/dev/null 2>&1 && return 0
    echo "The drone did not take it: it needs a link and an air unit with focus mode." >&2
    return 2
}

# PC video, a developer switch: the air unit sends the picture of a computer
# on its USB port in place of its camera's. ar8030-netfeed takes waybeam's
# place at the encoder's frame ring and on its port; the air's own
# "netfeed-video on|off" swaps the two (and shows that computer a small drive
# with the sender scripts). Nothing is saved: a reboot of the air unit brings
# the camera back. Whether it is on is asked of netfeed itself --
# /netfeed/status is its own path, waybeam answers 404 there -- so reading
# the switch needs no login. Setting it does: there is no API for it.
air_pc_video() {
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/netfeed/status" 2>/dev/null \
        | jq -e '.ok == true' >/dev/null 2>&1 && echo 1 || echo 0
}

set_air_pc_video() {
    local arg=off out rc
    case "$1" in
        on|true|1|yes) arg=on ;;
    esac
    out=$($SSH "netfeed-video $arg" 2>&1)
    rc=$?
    [ "$rc" -eq 0 ] && return 0
    case "$rc" in
        127) echo "This air unit has no PC video input." >&2 ;;
        124|137|143|255) echo "The drone did not answer." >&2 ;;
        *) echo "${out:-netfeed-video $arg: exit $rc}" | tail -n 1 >&2 ;;
    esac
    return 2
}

# Live image tuning through waybeam's IQ API (/api/v1/iq, /api/v1/iq/set --
# CV610 "_schema" shape: data.<group>.fields.<dotted field>). Live only:
# nothing here is persisted, the ISP falls back to the sensor tuning file
# whenever waybeam restarts or the air unit reboots. Writing a manual.* field
# also switches its group to manual (op_type 1); op_type 0 is back to auto.
waybeam_iq_json() {
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/iq" 2>/dev/null
}

waybeam_iq_field() {
    waybeam_iq_json | jq -r --arg g "$1" --arg f "$2" \
        '.data[$g].fields[$f] | if type == "array" then join(",") else . end // empty' 2>/dev/null
}

waybeam_iq_set() {
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/iq/set?$1=$2" >/dev/null 2>&1
}

# EV and sharpness are relative to the sensor tuning file's own values (AE
# target, sharpen curves), which the IQ API only reports as current values.
# The first menu change records them in /tmp on the air unit -- cleared by an
# air reboot together with the live IQ values it describes; a waybeam restart
# reloads the same tuning file, so the recorded baseline stays right. A new
# sensor bin (isp_binfile) clears it.
WAYBEAM_CAM_STATE=/tmp/gsmenu_cam

cam_state_get() {
    $SSH "sed -n 's/^$1=//p' $WAYBEAM_CAM_STATE 2>/dev/null" 2>/dev/null
}

cam_state_set() {
    $SSH "touch $WAYBEAM_CAM_STATE; sed -i '/^$1=/d' $WAYBEAM_CAM_STATE; echo '$1=$2' >> $WAYBEAM_CAM_STATE" >/dev/null 2>&1
}

# Records the current value of $1 (state key) from IQ field $2/$3 as the
# baseline, unless one is already recorded; prints the baseline.
cam_baseline() {
    local key="$1" base
    base=$(cam_state_get "$key")
    if [ -z "$base" ]; then
        base=$(waybeam_iq_field "$2" "$3")
        [ -n "$base" ] && cam_state_set "$key" "$base"
    fi
    echo "$base"
}

WAYBEAM_EV_STEPS="-1\n-0.7\n-0.3\n0\n+0.3\n+0.7\n+1"
WAYBEAM_LEVELS="auto\n0\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10"

# EV: exposure.auto.compensation (AE target, 0-255) = baseline * 2^EV, with
# 2^EV as a fixed x1000 table -- busybox awk here has no math support.
waybeam_ev_factor() {
    case "$1" in
        -1) echo 500 ;; -0.7) echo 616 ;; -0.3) echo 812 ;; 0) echo 1000 ;;
        +0.3) echo 1231 ;; +0.7) echo 1625 ;; +1) echo 2000 ;;
    esac
}

get_waybeam_ev() {
    local comp base ratio best="" bestd=-1 step f d
    comp=$(waybeam_iq_field exposure auto.compensation)
    [ -z "$comp" ] && return
    base=$(cam_state_get ev_base)
    [ -z "$base" ] && base=$comp            # never changed since boot
    [ "$base" -gt 0 ] 2>/dev/null || return
    ratio=$((comp * 1000 / base))
    for step in -1 -0.7 -0.3 0 +0.3 +0.7 +1; do
        f=$(waybeam_ev_factor "$step")
        d=$((ratio > f ? ratio - f : f - ratio))
        if [ "$bestd" -lt 0 ] || [ "$d" -lt "$bestd" ]; then
            bestd=$d
            best=$step
        fi
    done
    echo "$best"
}

set_waybeam_ev() {
    local base f comp
    f=$(waybeam_ev_factor "$1")
    [ -z "$f" ] && return
    base=$(cam_baseline ev_base exposure auto.compensation)
    [ "$base" -gt 0 ] 2>/dev/null || return
    comp=$(((base * f + 500) / 1000))
    [ "$comp" -gt 255 ] && comp=255
    [ "$comp" -lt 1 ] && comp=1
    waybeam_iq_set exposure.auto.compensation "$comp"
}

# Saturation: auto = saturation.op_type 0; 0-10 = manual.saturation 0-255.
get_waybeam_saturation() {
    local j
    j=$(waybeam_iq_json)
    [ -z "$j" ] && return
    echo "$j" | jq -r '.data.saturation.fields as $f |
        if $f.op_type == 0 then "auto" else ($f["manual.saturation"] / 25.5 | round | tostring) end' 2>/dev/null
}

set_waybeam_saturation() {
    if [ "$1" = "auto" ]; then
        waybeam_iq_set saturation.op_type 0
    else
        waybeam_iq_set saturation.manual.saturation "$(awk -v n="$1" 'BEGIN { print int(n * 25.5 + 0.5) }')"
    fi
}

# Contrast: csc.contr 0-100 (50 = the ISP's neutral point, which has no auto
# mode of its own) -- "auto" is 50, so level 5 reads back as "auto".
get_waybeam_contrast() {
    local v
    v=$(waybeam_iq_field csc contr)
    [ -z "$v" ] && return
    [ "$v" = "50" ] && echo auto || awk -v v="$v" 'BEGIN { print int(v / 10 + 0.5) }'
}

set_waybeam_contrast() {
    [ "$1" = "auto" ] && waybeam_iq_set csc.contr 50 || waybeam_iq_set csc.contr "$(($1 * 10))"
}

# Sharpness: auto = sharpen.op_type 0; 0-10 scales the tuning file's own
# manual texture/edge curves (32 per-gain entries each, 0-4095): 5 = as
# tuned, 0 = off, 10 = double.
get_waybeam_sharpness() {
    local op lvl
    op=$(waybeam_iq_field sharpen op_type)
    [ -z "$op" ] && return
    if [ "$op" = "0" ]; then
        echo auto
        return
    fi
    lvl=$(cam_state_get sharp_level)
    echo "${lvl:-5}"
}

set_waybeam_sharpness() {
    local tex edge scale
    if [ "$1" = "auto" ]; then
        waybeam_iq_set sharpen.op_type 0
        return
    fi
    tex=$(cam_baseline sharp_tex sharpen manual.texture_strength)
    edge=$(cam_baseline sharp_edge sharpen manual.edge_strength)
    [ -z "$tex" ] || [ -z "$edge" ] && return
    scale() { echo "$1" | awk -F, -v n="$2" '{ for (i = 1; i <= NF; i++) { v = int($i * n / 5 + 0.5); if (v > 4095) v = 4095; printf "%s%d", (i > 1 ? "," : ""), v } }'; }
    waybeam_iq_set sharpen.manual.texture_strength "$(scale "$tex" "$1")"
    waybeam_iq_set sharpen.manual.edge_strength "$(scale "$edge" "$1")"
    cam_state_set sharp_level "$1"
}

# sensor.mode is a bare pad/mode index with no inherent meaning on its own --
# /api/v1/modes is what turns it into something a human can read ("OS02K10
# 1080p100 RAW10"). Only pad 0 is offered; multi-pad (dual-sensor) boards would
# need a pad picker of their own.
waybeam_modes_json() {
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/modes" 2>/dev/null
}
waybeam_mode_desc_for_index() {
    local idx="$1"
    [ "$idx" = "-1" ] && { echo "Auto"; return; }
    waybeam_modes_json | jq -r --arg i "$idx" \
        '.data.pads[0].modes[] | select((.index|tostring)==$i) | .desc'
}
waybeam_mode_descs() {
    printf 'Auto\n'
    waybeam_modes_json | jq -r '[.data.pads[0].modes[].desc] | join("\n")'
}
waybeam_mode_index_for_desc() {
    local desc="$1"
    [ "$desc" = "Auto" ] && { echo -1; return; }
    waybeam_modes_json | jq -r --arg d "$desc" \
        '.data.pads[0].modes[] | select(.desc==$d) | .index' | head -1
}

# video0.size choices. CV610 and SigmaStar scale in front of the encoder, so
# 720p works from any sensor mode there. The AR9311 (BetaFPV P1) has no scaler
# in its open camera chain: it encodes exactly what a sensor mode delivers, so
# its sizes are the ones /api/v1/modes lists (1920x1080 only today) and
# anything else is refused by waybeam's /set.
waybeam_backend() {
    curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/version" 2>/dev/null \
        | jq -r '.data.backend // empty' 2>/dev/null
}
waybeam_video_sizes() {
    if [ "$(waybeam_backend)" = "ar9311" ]; then
        waybeam_modes_json | jq -r \
            '[.data.pads[0].modes[] | "\(.width)x\(.height)"] | unique | join("\n")'
    else
        printf '1280x720\n1920x1080'
    fi
}

# video0.resilience choices: the presets the air's encoder runs, as waybeam's
# /api/v1/capabilities lists them, each with what it does on that air unit as
# its tip (ui.optionTips, waybeam 0.115+; older ones list only the names). The
# AR9311 has no SVC-T, so no rally, range or fpv; before waybeam 0.98 its /set
# took fpv anyway, saved it, and waybeam then refused its own config on every
# start. With intra refresh it sends no periodic IDR, so sprint and patrol
# would run as racing and endurance. That waybeam lists nothing, so the AR9311
# list is spelled out here for it.
waybeam_resilience_presets() {
    local opts
    opts=$(curl -s -m "$WAYBEAM_TIMEOUT" "http://$REMOTE_IP/api/v1/capabilities" 2>/dev/null \
        | jq -r '.data.fields["video0.resilience"].ui | (.optionTips // {}) as $t
            | .options // empty | map(if $t[.] then . + "\u001f" + $t[.] else . end) | join("\n")' 2>/dev/null)
    if [ -n "$opts" ]; then
        printf '%s' "$opts"
    elif [ "$(waybeam_backend)" = "ar9311" ]; then
        printf 'off\nrescue\nquality\nracing\nendurance'
    else
        printf 'off\nrescue\nquality\nsprint\nracing\nrally\nendurance\npatrol\nrange\nfpv'
    fi
}

# isp.sensorBin is a full path (e.g. /etc/sensors/cam_os02k10_100fps_xg1_day.bin)
# with no listing endpoint of its own -- unlike majestic's sensor_file, waybeam's
# REST API doesn't expose the air unit's filesystem, so this still goes over the
# same SSH ($SSH, root/$SSH_PASS) the majestic camera section above uses,
# confirmed reachable on a live CV610 waybeam unit the same as any other OpenIPC
# air unit. Not part of refresh_cache()'s periodic pull -- listed on demand only,
# since swapping calibration bins is rare compared to how often this page opens.
list_waybeam_sensor_bins() {
    $SSH "find /etc/sensors/ -type f -name '*.bin'" 2>/dev/null \
        | sed 's/^\/etc\/sensors\///' | sed 's/\.bin$//' | sort
}

# ar8030-lifecycled's HTTP control API (ar8030-transport/lifecycled/,
# lifecycle_http.c) -- runs on BOTH ends of the link, same binary/port, one
# per side ($REMOTE_IP:8899 for the air unit's own radio, 127.0.0.1:8899 for
# this ground unit's own radio -- ar8030-transport-rx's own
# S98ar8030-transport-rx runs it locally here). "side" below is "air" or
# "gs". Responses are flat JSON (no "data" wrapper, unlike waybeam's API):
#   GET  /api/v1/status                       -> {"ok":true,"role":...,"state":...,"bandwidth_mhz":N,"paired":bool,...}
#   POST /api/v1/bandwidth?mhz=<1|2|5|10|20|40> -> persisted, survives reconnects (the ground's
#                                                   uplink: live link only, see S98ar8030-transport-rx)
#   POST /api/v1/bandwidth?mhz=auto           -> air unit: persisted; it sets no bandwidth, the ground's
#                                                chip steps the video's ({"bandwidth_auto":true} in status)
#   POST /api/v1/bandwidth?auto=<0|1>         -> ground: its chip's bandwidth policy for the video it
#                                                receives (follows the air unit's setting, see
#                                                hooks.d/connected/40-bw-auto.sh); 409 if its radio
#                                                config has no usable bw_auto block
#   GET  /api/v1/channel                      -> {"channel":"auto"|N|null,...,"table_mhz":[...]}
#   POST /api/v1/channel?chan=<index|auto>    -> persisted on the air unit (AP), which owns the channel
#   GET  /api/v1/power                        -> {"power":"auto"|mW|null,"power_dbm":N,"power_levels":[...]}
#   POST /api/v1/power?level=<mW|auto>        -> persisted, per side
#   GET  /api/v1/frame-change                 -> {"frame_change":0|1|2|null,"frame_change_applied":bool|null,...}
#   POST /api/v1/frame-change?mode=<0|1|2>    -> persisted on the air unit (AP), which owns it
#   GET  /api/v1/standby                      -> {"enabled":bool|null,"standby":bool|null,"standby_dbm":N|null,...}
#   POST /api/v1/standby?enabled=<0|1>        -> persisted on the air unit; 409 without a low-power mode
#   POST /api/v1/linkctl?cmd=<c>&args=<...>   -> {"ok":true,"exit_code":0,"output":"..."}, one-shot passthrough
LIFECYCLED_TIMEOUT=5

lifecycled_url() {
    [ "$1" = "air" ] && echo "http://$REMOTE_IP:8899" || echo "http://127.0.0.1:8899"
}

lifecycled_status_json() {
    curl -s -m "$LIFECYCLED_TIMEOUT" "$(lifecycled_url "$1")/api/v1/status" 2>/dev/null
}

# The air unit's bandwidth: "auto" while it leaves the video bandwidth to
# this ground's chip, else MHz.
get_lifecycled_bandwidth() {
    lifecycled_status_json "$1" |
        jq -r 'if .bandwidth_auto == true then "auto" else (.bandwidth_mhz // empty) end' 2>/dev/null
}

# "auto" on the air unit also switches this ground's chip policy on (as
# hooks.d/connected/40-bw-auto.sh does after every connect); a fixed
# bandwidth switches it off first. Either order keeps one side from undoing
# what the other does: the air unit re-applies a fixed bandwidth it no
# longer sees, and a policy left on keeps narrowing.
set_lifecycled_bandwidth() {
    local side="$1" mhz="$2"
    local air gs
    air="$(lifecycled_url air)/api/v1/bandwidth" gs="$(lifecycled_url gs)/api/v1/bandwidth"
    if [ "$side" = "air" ] && [ "$mhz" = "auto" ]; then
        curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "${air}?mhz=auto" >/dev/null 2>&1
        curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "${gs}?auto=1" >/dev/null 2>&1
    elif [ "$side" = "air" ]; then
        curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "${gs}?auto=0" >/dev/null 2>&1
        curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "${air}?mhz=${mhz}" >/dev/null 2>&1
    else
        curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "$(lifecycled_url "$side")/api/v1/bandwidth?mhz=${mhz}" >/dev/null 2>&1
    fi
}

# Output power: a level in mW or "auto" (ground only), persisted per side by
# that side's own lifecycled. Shown as "500 mW"/"auto"; the level set comes
# from the API (power_levels), since air and ground offer different ones.
lifecycled_power_json() {
    curl -s -m "$LIFECYCLED_TIMEOUT" "$(lifecycled_url "$1")/api/v1/power" 2>/dev/null
}

get_lifecycled_power() {
    lifecycled_power_json "$1" | jq -r \
        '.power | if . == null then empty elif . == "auto" then "auto" else (tostring + " mW") end' 2>/dev/null
}

list_lifecycled_power_levels() {
    lifecycled_power_json "$1" | jq -r \
        '.power_levels[] | if . == "auto" then "auto" else (tostring + " mW") end' 2>/dev/null
}

# The dropdown hands over the whole option ("100 mW", "32 (6075 MHz)") as one
# argument -- only its first word is the value.
first_word() { echo "$1" | awk '{print $1}'; }

set_lifecycled_power() {
    local side="$1" level
    level=$(first_word "$2")
    curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "$(lifecycled_url "$side")/api/v1/power?level=${level}" >/dev/null 2>&1
}

# Channel: owned and persisted by the air unit's lifecycled (the AP); a
# change there retunes both ends together over the live link. Shown as
# "auto" or "<index> (<MHz> MHz)" from the chip's own channel table
# (table_mhz), so the picker always matches the table ar8030.json defines.
lifecycled_channel_json() {
    curl -s -m "$LIFECYCLED_TIMEOUT" "$(lifecycled_url "$1")/api/v1/channel" 2>/dev/null
}

get_lifecycled_channel() {
    lifecycled_channel_json "$1" | jq -r \
        '.channel as $c | if $c == null then empty elif $c == "auto" then "auto"
         else ($c|tostring) + " (" + ((.table_mhz[$c] // "?")|tostring) + " MHz)" end' 2>/dev/null
}

list_lifecycled_channels() {
    lifecycled_channel_json "$1" | jq -r \
        '"auto", (.table_mhz | to_entries[] | (.key|tostring) + " (" + (.value|tostring) + " MHz)")' 2>/dev/null
}

set_lifecycled_channel() {
    local side="$1" chan
    chan=$(first_word "$2")
    curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "$(lifecycled_url "$side")/api/v1/channel?chan=${chan}" >/dev/null 2>&1
}

# Frame structure: the air unit's (AP's) BB_SET_FRAME_CHANGE mode, persisted
# by its lifecycled and re-applied after every connect/relink. Shown as the
# mode number, what it does is the option's tip; the set takes the first word.
# Empty when the air's lifecycled predates /api/v1/frame-change.
get_lifecycled_frame_change() {
    curl -s -m "$LIFECYCLED_TIMEOUT" "$(lifecycled_url "$1")/api/v1/frame-change" 2>/dev/null |
        jq -r '.frame_change // empty' 2>/dev/null
}

set_lifecycled_frame_change() {
    local side="$1" mode
    mode=$(first_word "$2")
    curl -s -m "$LIFECYCLED_TIMEOUT" -X POST "$(lifecycled_url "$side")/api/v1/frame-change?mode=${mode}" >/dev/null 2>&1
}

# Low power when disarmed: whether the air unit drops to its standby power
# (lifecycled --standby-dbm) while the FC reports disarmed, persisted by the
# air's lifecycled; the board's image sets the default (--standby-default).
# The overheat pause lowers the power either way. A switch: 1/0 out, on/off
# in. Empty when the air's lifecycled has no low-power mode or predates
# /api/v1/standby; a set then fails with a message instead of doing nothing.
get_lifecycled_standby() {
    curl -s -m "$LIFECYCLED_TIMEOUT" "$(lifecycled_url "$1")/api/v1/standby" 2>/dev/null |
        jq -r 'if .enabled == null then empty elif .enabled then 1 else 0 end' 2>/dev/null
}

set_lifecycled_standby() {
    local side="$1" on
    case "$2" in
        on|true|1|yes) on=1 ;;
        *)             on=0 ;;
    esac
    curl -s -f -m "$LIFECYCLED_TIMEOUT" -X POST "$(lifecycled_url "$side")/api/v1/standby?enabled=${on}" \
        >/dev/null 2>&1 && return 0
    echo "The drone did not take it: it needs a link and an image with this setting." >&2
    return 2
}

lifecycled_status_summary() {
    local j
    j=$(lifecycled_status_json "$1")
    if [ -z "$j" ]; then
        echo "unreachable"
        return
    fi
    echo "$j" | jq -r \
        '.state + " slot=" + (.connected_slot|tostring) + " bw=" +
         (if .bandwidth_mhz == 2 then "2.5" elif .bandwidth_mhz == 1 then "1.25" else (.bandwidth_mhz|tostring) end) + "MHz" +
         (if .bandwidth_auto == true then " (auto)" else "" end) +
         (if .power == null then "" elif .power == "auto" then " pwr=auto" else " pwr=" + (.power|tostring) + "mW" end) +
         (if .paired then " (paired)" else " (not paired)" end)' 2>/dev/null
}


# ══════════════════════════════════════════════════════════════════════════════
# Cache refresh (only for air get commands)
# ══════════════════════════════════════════════════════════════════════════════

case "$@" in
  "get air waybeam"*|"get air artosyn"*)
    # None of these fields read $CACHE_DIR/{majestic,wfb,alink,aalink}.* or
    # sensor.txt's ipcinfo-filtered listing -- waybeam has its own REST API
    # (get_waybeam_value) and its own on-demand SSH bin-file listing
    # (list_waybeam_sensor_bins) below, and ar8030's radio params are neither
    # of those either. Skip the refresh so opening these pages doesn't pull a
    # cache nothing here uses.
    ;;
  "get air"*)
    refresh_cache
    ;;
esac

# ══════════════════════════════════════════════════════════════════════════════
# Main command dispatch
# ══════════════════════════════════════════════════════════════════════════════

case "$@" in

# ── Air: WFB-NG ─────────────────────────────────────────────────────────────

    "get air wfbng power")
        get_wfb_value '.wireless.txpower'
        emit_values "1\n20\n25\n30\n35\n40\n45\n50\n55\n58"
        ;;
    "get air wfbng air_channel")
        channel=$(get_wfb_value '.wireless.channel' | tr -d '\n')
        iw list | grep "\[$channel\]" | tr -d '[]' | awk '{print $4 " (" $2 " " $3 ")"}' | sort -n | uniq | tr -d '\n'
        emit_values_cmd list_wifi_channels
        ;;
    "get air wfbng width")
        get_wfb_value '.wireless.width'
        emit_values "20\n40"
        ;;
    "get air wfbng mcs_index")
        get_wfb_value '.broadcast.mcs_index'
        emit_values "0 10"
        ;;
    "get air wfbng stbc")
        get_wfb_value '.broadcast.stbc'
        ;;
    "get air wfbng ldpc")
        get_wfb_value '.broadcast.ldpc'
        ;;
    "get air wfbng fec_k")
        get_wfb_value '.broadcast.fec_k'
        emit_values "0 15"
        ;;
    "get air wfbng fec_n")
        get_wfb_value '.broadcast.fec_n'
        emit_values "0 15"
        ;;
    "get air wfbng mlink")
        get_wfb_value '.wireless.mlink'
        emit_values "1500\n1600\n1700\n1800\n1900\n2000\n2100\n2200\n2300\n2400\n2500\n2600\n2700\n2800\n2900\n3000\n3100\n3200\n3300\n3400\n3500\n3600\n3700\n3800\n3900\n4000"
        ;;
    "get air wfbng adaptivelink")
        $SSH grep ^alink_drone /etc/rc.local | grep -q 'alink_drone' && echo 1 || echo 0
        ;;

    "set air wfbng power"*)
        $SSH wifibroadcast cli -s .wireless.txpower $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng air_channel"*)
        channel=$(echo $5 | awk '{print $1}')
        $SSH wifibroadcast cli -s .wireless.channel $channel
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        sed -i "s/^wifi_channel =.*/wifi_channel = $channel/" /etc/wifibroadcast.cfg
        /etc/init.d/S98wifibroadcast restart
        ;;
    "set air wfbng width"*)
        $SSH wifibroadcast cli -s .wireless.width $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng mcs_index"*)
        $SSH wifibroadcast cli -s .broadcast.mcs_index $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng stbc"*)
        if [ "$5" = "on" ]; then
            $SSH wifibroadcast cli -s .broadcast.stbc 1
        else
            $SSH wifibroadcast cli -s .broadcast.stbc 0
        fi
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng ldpc"*)
        if [ "$5" = "on" ]; then
            $SSH wifibroadcast cli -s .broadcast.ldpc 1
        else
            $SSH wifibroadcast cli -s .broadcast.ldpc 0
        fi
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng fec_k"*)
        $SSH wifibroadcast cli -s .broadcast.fec_k $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng fec_n"*)
        $SSH wifibroadcast cli -s .broadcast.fec_n $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng mlink"*)
        $SSH wifibroadcast cli -s .wireless.mlink $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air wfbng adaptivelink"*)
        if [ "$5" = "on" ]; then
            $SSH 'sed -i "/alink_drone &/d" /etc/rc.local && sed -i -e "\$i alink_drone &" /etc/rc.local && cli -s .video0.qpDelta -12 && killall -1 majestic && (nohup alink_drone >/dev/null 2>&1 &)'
        else
            $SSH 'killall -q -9 alink_drone;  sed -i "/alink_drone &/d" /etc/rc.local  ; cli -d .video0.qpDelta && killall -1 majestic'
        fi
        ;;

# ── Air: Camera ──────────────────────────────────────────────────────────────

    "get air camera mirror")
        [ "$(get_majestic_value '.image.mirror')" = "true" ] && echo 1 || echo 0
        ;;
    "get air camera flip")
        [ "$(get_majestic_value '.image.flip')" = "true" ] && echo 1 || echo 0
        ;;
    "get air camera contrast")
        get_majestic_value '.image.contrast'
        emit_values "0 100"
        ;;
    "get air camera hue")
        get_majestic_value '.image.hue'
        emit_values "0 100"
        ;;
    "get air camera saturation")
        get_majestic_value '.image.saturation'
        emit_values "0 100"
        ;;
    "get air camera luminace")
        get_majestic_value '.image.luminance'
        emit_values "0 100"
        ;;
    "get air camera size")
        get_majestic_value '.video0.size'
        emit_values "1280x720\n1456x816\n1920x1080\n1440x1080\n1920x1440\n2104x1184\n2208x1248\n2240x1264\n2312x1304\n2436x1828\n2512x1416\n2560x1440\n2560x1920\n2720x1528\n2944x1656\n3200x1800\n3840x2160"
        ;;
    "get air camera video_mode")
        send_cmd get_current_video_mode
        emit_values_cmd send_cmd get_all_video_modes
        ;;
    "get air camera fps")
        get_majestic_value '.video0.fps'
        emit_values "60\n90\n120"
        ;;
    "get air camera bitrate")
        get_majestic_value '.video0.bitrate'
        emit_values "1000\n2000\n3000\n4000\n5000\n6000\n7000\n8000\n9000\n10000\n11000\n12000\n13000\n14000\n15000\n16000\n17000\n18000\n19000\n20000\n21000\n22000\n23000\n24000\n25000\n26000\n27000\n28000\n29000\n30000"
        ;;
    "get air camera codec")
        get_majestic_value '.video0.codec'
        emit_values "h264\nh265"
        ;;
    "get air camera gopsize")
        get_majestic_value '.video0.gopSize'
        emit_values "0 10"
        ;;
    "get air camera rc_mode")
        get_majestic_value '.video0.rcMode'
        emit_values "vbr\navbr\ncbr"
        ;;
    "get air camera rec_enable")
        [ "$(get_majestic_value '.records.enabled')" = "true" ] && echo 1 || echo 0
        ;;
    "get air camera rec_split")
        get_majestic_value '.records.split'
        emit_values "0 60"
        ;;
    "get air camera rec_maxusage")
        get_majestic_value '.records.maxUsage'
        emit_values "0 100"
        ;;
    "get air camera exposure")
        get_majestic_value '.isp.exposure'
        emit_values "5 50"
        ;;
    "get air camera antiflicker")
        get_majestic_value '.isp.antiFlicker'
        emit_values "disabled\n50\n60"
        ;;
    "get air camera sensor_file")
        basename -s .bin $(basename $(get_majestic_value '.isp.sensorConfig'))
        emit_values "$(cat /tmp/gsmenu_cache/sensor.txt)"
        ;;
    "get air camera fpv_enable")
        get_majestic_value '.fpv.enabled' | grep -q true && echo 1 || echo 0
        ;;
    "get air camera noiselevel")
        get_majestic_value '.fpv.noiseLevel'
        emit_values "0 1"
        ;;
    "get air camera audio_enabled")
        get_majestic_value '.audio.enabled' | grep -q true && echo 1 || echo 0
        ;;
    "get air camera audio_volume")
        get_majestic_value '.audio.volume'
        emit_values "0 100"
        ;;
    "get air camera audio_srate")
        get_majestic_value '.audio.srate'
        emit_values "8000\n16000\n32000\n48000"
        ;;

    "set air camera mirror"*)
        if [ "$5" = "on" ]; then
            $SSH 'cli -s .image.mirror true && killall -1 majestic'
        else
            $SSH 'cli -s .image.mirror false && killall -1 majestic'
        fi
        ;;
    "set air camera flip"*)
        if [ "$5" = "on" ]; then
            $SSH 'cli -s .image.flip true && killall -1 majestic'
        else
            $SSH 'cli -s .image.flip false && killall -1 majestic'
        fi
        ;;
    "set air camera contrast"*)
        $SSH "cli -s .image.contrast $5 && killall -1 majestic"
        ;;
    "set air camera hue"*)
        $SSH "cli -s .image.hue $5 && killall -1 majestic"
        ;;
    "set air camera saturation"*)
        $SSH "cli -s .image.saturation $5 && killall -1 majestic"
        ;;
    "set air camera luminace"*)
        $SSH "cli -s .image.luminance $5 && killall -1 majestic"
        ;;
    "set air camera size"*)
        $SSH "cli -s .video0.size $5 && killall -1 majestic"
        ;;
    "set air camera video_mode"*)
        echo set_simple_video_mode "$5" | nc -w 11 $REMOTE_IP 12355
        ;;
    "set air camera fps"*)
        $SSH "cli -s .video0.fps $5 && killall -1 majestic"
        ;;
    "set air camera bitrate"*)
        $SSH "cli -s .video0.bitrate $5 && killall -1 majestic"
        ;;
    "set air camera codec"*)
        $SSH "cli -s .video0.codec $5 && killall -1 majestic"
        ;;
    "set air camera gopsize"*)
        $SSH "cli -s .video0.gopSize $5 && killall -1 majestic"
        ;;
    "set air camera rc_mode"*)
        $SSH "cli -s .video0.rcMode $5 && killall -1 majestic"
        ;;
    "set air camera rec_enable"*)
        if [ "$5" = "on" ]; then
            $SSH 'cli -s .records.enable true && killall -1 majestic'
        else
            $SSH 'cli -s .records.enable false && killall -1 majestic'
        fi
        ;;
    "set air camera rec_split"*)
        $SSH "cli -s .records.split $5 && killall -1 majestic"
        ;;
    "set air camera rec_maxusage"*)
        $SSH "cli -s .records.maxUsage $5 && killall -1 majestic"
        ;;
    "set air camera exposure"*)
        $SSH "cli -s .isp.exposure $5 && killall -1 majestic"
        ;;
    "set air camera antiflicker"*)
        $SSH "cli -s .isp.antiFlicker $5 && killall -1 majestic"
        ;;
    "set air camera sensor_file"*)
        $SSH "cli -s .isp.sensorConfig /etc/sensors/${5}.bin && killall -1 majestic"
        ;;
    "set air camera fpv_enable"*)
        if [ "$5" = "on" ]; then
            $SSH 'cli -s .fpv.enabled true && killall -1 majestic'
        else
            $SSH 'cli -s .fpv.enabled false && killall -1 majestic'
        fi
        ;;
    "set air camera noiselevel"*)
        $SSH "cli -s .fpv.noiseLevel $5 && killall -1 majestic"
        ;;
    "set air camera audio_enabled"*)
        if [ "$5" = "on" ]; then
            $SSH 'cli -s .audio.enabled true && killall -1 majestic'
        else
            $SSH 'cli -s .audio.enabled false && killall -1 majestic'
        fi
        ;;
    "set air camera audio_volume"*)
        $SSH "cli -s .audio.volume $5 && killall -1 majestic"
        ;;
    "set air camera audio_srate"*)
        $SSH "cli -s .audio.srate $5 && killall -1 majestic"
        ;;

# ── Air: Waybeam (REST API camera, Artosyn mode) ────────────────────────────
# Talks to waybeam_venc's own REST API on $REMOTE_IP (192.168.100.1 over the
# ar8030 ar_net0 TUN bridge in production) via get_waybeam_value/set_waybeam_value
# above. Field names/enums confirmed against a live unit and against
# web/dashboard.html in OpenIPC/waybeam_venc (its built-in "API Reference" tab
# and ENUMS table are the source of truth here, not this comment).

    "get air waybeam sensor_mode")
        waybeam_mode_desc_for_index "$(get_waybeam_value sensor.mode)"
        emit_values_cmd waybeam_mode_descs
        ;;
    "get air waybeam isp_binfile")
        cur=$(get_waybeam_value isp.sensorBin)
        [ -n "$cur" ] && basename -s .bin "$cur"
        emit_values_cmd list_waybeam_sensor_bins
        ;;
    "get air waybeam image_rotate180")
        # image.rotate isn't supported on this backend -- flip+mirror together
        # is the 180deg-rotation equivalent, always set/read as a pair. Only
        # report "on" when both agree; a mismatch (set some other way) reads
        # as "off" rather than guessing.
        [ "$(get_waybeam_value image.flip)" = "true" ] && [ "$(get_waybeam_value image.mirror)" = "true" ] \
            && echo 1 || echo 0
        ;;
    "get air waybeam video_size")
        get_waybeam_value video0.size
        emit_values_cmd waybeam_video_sizes
        ;;
    "get air waybeam video_resilience")
        get_waybeam_value video0.resilience
        emit_values_cmd waybeam_resilience_presets
        ;;
    "get air waybeam video_strip_balance")
        v=$(waybeam_strip_balance)
        if [ -n "$v" ]; then
            echo "$v"
            emit_values "0\n25\n50\n75\n100"
        else
            echo "n/a"
            emit_values "n/a"
        fi
        ;;
    "get air waybeam video_refresh_style")
        v=$(waybeam_refresh_style)
        if [ -n "$v" ]; then
            echo "$v"
            emit_values "auto\nclassic\nrows\nscattered"
        else
            echo "n/a"
            emit_values "n/a"
        fi
        ;;
    "get air waybeam video_focus")
        waybeam_focus
        ;;
    "get air waybeam video_pc_input")
        air_pc_video
        ;;
    "get air waybeam audio_enabled")
        [ "$(get_waybeam_value audio.enabled)" = "true" ] && echo 1 || echo 0
        ;;
    "get air waybeam image_ev")
        get_waybeam_ev
        emit_values "$WAYBEAM_EV_STEPS"
        ;;
    "get air waybeam image_saturation")
        get_waybeam_saturation
        emit_values "$WAYBEAM_LEVELS"
        ;;
    "get air waybeam image_sharpness")
        get_waybeam_sharpness
        emit_values "$WAYBEAM_LEVELS"
        ;;
    "get air waybeam image_contrast")
        get_waybeam_contrast
        emit_values "$WAYBEAM_LEVELS"
        ;;

    "set air waybeam sensor_mode"*)
        set_waybeam_value sensor.mode "$(waybeam_mode_index_for_desc "$5")"
        ;;
    "set air waybeam isp_binfile"*)
        set_waybeam_value isp.sensorBin "/etc/sensors/$5.bin"
        # New tuning file: the recorded EV/sharpness baselines are stale.
        $SSH "rm -f $WAYBEAM_CAM_STATE" >/dev/null 2>&1
        ;;
    "set air waybeam image_rotate180"*)
        if [ "$5" = "on" ]; then
            set_waybeam_value image.flip true
            sleep 5
            set_waybeam_value image.mirror true
        else
            set_waybeam_value image.flip false
            sleep 5
            set_waybeam_value image.mirror false
        fi
        ;;
    "set air waybeam video_size"*)
        set_waybeam_value video0.size "$5"
        ;;
    "set air waybeam video_resilience"*)
        set_waybeam_value video0.resilience "$5"
        ;;
    "set air waybeam video_strip_balance"*)
        [ "$5" != "n/a" ] && set_waybeam_value video0.stripBalance "$5"
        ;;
    "set air waybeam video_refresh_style"*)
        [ "$5" != "n/a" ] && set_waybeam_value video0.refreshStyle "$5"
        ;;
    "set air waybeam video_focus"*)
        set_waybeam_focus "$5"
        ;;
    "set air waybeam video_pc_input"*)
        set_air_pc_video "$5"
        ;;
    "set air waybeam audio_enabled"*)
        [ "$5" = "on" ] && set_waybeam_value audio.enabled true || set_waybeam_value audio.enabled false
        ;;
    "set air waybeam image_ev"*)
        set_waybeam_ev "$5"
        ;;
    "set air waybeam image_saturation"*)
        set_waybeam_saturation "$5"
        ;;
    "set air waybeam image_sharpness"*)
        set_waybeam_sharpness "$5"
        ;;
    "set air waybeam image_contrast"*)
        set_waybeam_contrast "$5"
        ;;

# ── Air: Telemetry ───────────────────────────────────────────────────────────

    "get air telemetry serial")
        if [ $AIR_FIRMWARE_TYPE = "wfb" ]; then
            $SSH wifibroadcast cli -g .telemetry.serial
        elif [ $AIR_FIRMWARE_TYPE = "apfpv" ]; then
            tty=$($SSH "fw_printenv -n msposd_tty")
            if [ ! -z $tty ]; then
                basename "$tty"
            else
                echo ttyS2
            fi
        fi
        emit_values "ttyS0\nttyS1\nttyS2\nttyS3"
        ;;
    "get air telemetry router")
        $SSH wifibroadcast cli -g .telemetry.router
        emit_values "mavfwd\nmsposd"
        ;;
    "get air telemetry osd_fps")
        $SSH wifibroadcast cli -g .telemetry.osd_fps
        emit_values "0 60"
        ;;
    "get air telemetry gs_rendering")
        $SSH 'grep "\-z \"\$size\"" /usr/bin/wifibroadcast' | grep -q size && echo 0 || echo 1
        ;;

    "set air telemetry serial"*)
        if [ "$5" = "ttyS0" ]; then
          $SSH "sed -i 's/^console::respawn:\/sbin\/getty -L console 0 vt100/#console::respawn:\/sbin\/getty -L console 0 vt100/' /etc/inittab ; kill -HUP 1"
        else
          $SSH "sed -i 's/^#console::respawn:\/sbin\/getty -L console 0 vt100/console::respawn:\/sbin\/getty -L console 0 vt100/' /etc/inittab ; kill -HUP 1"
        fi
        if [ $AIR_FIRMWARE_TYPE = "wfb" ]; then
            $SSH wifibroadcast cli -s .telemetry.serial $5
            $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        elif [ $AIR_FIRMWARE_TYPE = "apfpv" ]; then
            $SSH "fw_setenv msposd_tty /dev/$5; /etc/init.d/S99msposd stop ; /etc/init.d/S99msposd stop ; sleep 1; /etc/init.d/S99msposd start"
        fi
        ;;
    "set air telemetry router"*)
        $SSH wifibroadcast cli -s .telemetry.router $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air telemetry osd_fps"*)
        $SSH wifibroadcast cli -s .telemetry.osd_fps $5
        $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        ;;
    "set air telemetry gs_rendering"*)
        if [ "$5" = "on" ]; then
            $SSH 'sed -i "s/-o 127\.0\.0\.1:\"\$port_tx\" -z \"\$size\"/-o 10\.5\.0\.1:\"\$port_tx\"/" /usr/bin/wifibroadcast'
            $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        else
            $SSH 'sed -i "s/-o 10\.5\.0\.1:\"\$port_tx\"/-o 127\.0\.0\.1:\"\$port_tx\" -z \"\$size\"/" /usr/bin/wifibroadcast'
            $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        fi
        ;;

# ── Air: Alink ───────────────────────────────────────────────────────────────

    "get air alink power_level_0_to_4")
        get_alink_value power_level_0_to_4
        emit_values "0\n1\n2\n3\n4"
        ;;
    "get air alink fallback_ms")
        get_alink_value fallback_ms
        emit_values "1 2000"
        ;;
    "get air alink hold_fallback_mode_s")
        get_alink_value hold_fallback_mode_s
        emit_values "1 10"
        ;;
    "get air alink min_between_changes_ms")
        get_alink_value min_between_changes_ms
        emit_values "1 10000"
        ;;
    "get air alink hold_modes_down_s")
        get_alink_value hold_modes_down_s
        emit_values "1 10"
        ;;
    "get air alink hysteresis_percent")
        get_alink_value hysteresis_percent
        emit_values "0 100"
        ;;
    "get air alink hysteresis_percent_down")
        get_alink_value hysteresis_percent_down
        emit_values "0 100"
        ;;
    "get air alink exp_smoothing_factor")
        get_alink_value exp_smoothing_factor
        emit_values "0 1.6"
        ;;
    "get air alink exp_smoothing_factor_down")
        get_alink_value exp_smoothing_factor_down
        emit_values "0 1.6"
        ;;
    "get air alink check_xtx_period_ms")
        get_alink_value check_xtx_period_ms
        emit_values "1 5000"
        ;;
    "get air alink request_keyframe_interval_ms")
        get_alink_value request_keyframe_interval_ms
        emit_values "1 5000"
        ;;
    "get air alink osd_level")
        get_alink_value osd_level
        emit_values "0\n1\n2\n3\n4\n5\n6"
        ;;
    "get air alink multiply_font_size_by")
        get_alink_value multiply_font_size_by
        emit_values "0 1.5"
        ;;
    "get air alink"*)
        get_alink_value $4
        ;;

    "set air alink"*)
        if [ "$5" = "off" ]; then
            $SSH 'sed -i "s/'$4'=.*/'$4'=0/" /etc/alink.conf; killall -9 alink_drone ; alink_drone &'
        elif [ "$5" = "on" ]; then
            $SSH 'sed -i "s/'$4'=.*/'$4'=1/" /etc/alink.conf; killall -9 alink_drone ; alink_drone &'
        elif [ "$4" = "txprofiles" ]; then
            $SCP $CACHE_DIR/txprofiles.conf root@$REMOTE_IP:$TXPROFILES_CONF
            $SSH 'killall -9 alink_drone ; alink_drone &'
        else
            $SSH 'sed -i "s/'$4'=.*/'$4'='$5'/" /etc/alink.conf; killall -9 alink_drone ; alink_drone &'
        fi
        ;;

# ── Air: Aalink ──────────────────────────────────────────────────────────────

    "get air aalink SHOW_SIGNAL_BARS")
        [ "$(get_aalink_value 'SHOW_SIGNAL_BARS')" = "true" ] && echo 1 || echo 0
        ;;
    "get air aalink channel")
        send_cmd get_current_ap_channel
        emit_values_cmd send_cmd get_all_ap_channels
        ;;
    "get air aalink SCALE_TX_POWER")
        get_aalink_value SCALE_TX_POWER
        emit_values "0.2 1.2"
        ;;
    "get air aalink THRESH_SHIFT")
        get_aalink_value THRESH_SHIFT
        emit_values "-50 50"
        ;;
    "get air aalink OSD_SCALE")
        get_aalink_value OSD_SCALE
        emit_values "0.2 2"
        ;;
    "get air aalink OSD_LEVEL")
        get_aalink_value OSD_LEVEL
        emit_values "0\n1\n2\n3"
        ;;
    "get air aalink THROUGHPUT_PCT")
        get_aalink_value THROUGHPUT_PCT
        emit_values "0 100"
        ;;
    "get air aalink HIGH_TEMP")
        get_aalink_value HIGH_TEMP
        emit_values "70 100"
        ;;
    "get air aalink MCS_SOURCE")
        get_aalink_value MCS_SOURCE
        emit_values "lowest\ndownlink"
        ;;
    "get air aalink"*)
        get_aalink_value $4
        ;;

    "set air aalink channel"*)
        echo "set_ap_channel $5" | nc -w 11 $REMOTE_IP 12355
        ;;
    "set air aalink SHOW_SIGNAL_BARS"*)
        case "$5" in
        on|true|1|yes)  val=true  ;;
        *)              val=false ;;
        esac
        $SSH "sed -i 's/^SHOW_SIGNAL_BARS=.*/SHOW_SIGNAL_BARS=$val/' /etc/aalink.conf && kill -SIGHUP \$(pidof aalink)"
        ;;
    "set air aalink"*)
        $SSH 'sed -i "s/^'$4'=.*/'$4'='$5'/" /etc/aalink.conf; kill -SIGHUP $(pidof aalink)'
        ;;

# ── Air: Artosyn ─────────────────────────────────────────────────────────────
# ar8030-lifecycled's HTTP control API on the air unit ($REMOTE_IP:8899, see
# lifecycled_url() above). All five are lifecycled-persisted: bandwidth and
# output power per side, the channel, the frame structure and the low power
# when disarmed by the air unit alone (it owns them -- a channel change here
# retunes both ends together over the live link; a frame structure change
# applies at once while linked).

    "get air artosyn bandwidth")
        get_lifecycled_bandwidth air
        emit_values "auto\n1\n2\n5\n10\n20\n40"
        ;;
    "get air artosyn power")
        get_lifecycled_power air
        emit_values_cmd list_lifecycled_power_levels air
        ;;
    "get air artosyn channel")
        get_lifecycled_channel air
        emit_values_cmd list_lifecycled_channels air
        ;;
    "get air artosyn frame_change")
        get_lifecycled_frame_change air
        # Bench Ascent Lite + VRX Pro 11-12: mode 2 ~15 % less capacity, the latency
        # target ~8 ms lower; mode 0 below mode 2 on both
        emit_values "1\x1fLong radio cycle (8 ms): the most video bitrate\n2\x1fShort radio cycle (4.7 ms): ~8 ms less latency, ~15%% less bitrate\n0\x1fThe chip's own cycle (5.6 ms): less bitrate and more latency than 2"
        ;;
    "get air artosyn standby")
        get_lifecycled_standby air
        ;;

    "set air artosyn bandwidth"*)
        set_lifecycled_bandwidth air "$5"
        ;;
    "set air artosyn power"*)
        set_lifecycled_power air "$5"
        ;;
    "set air artosyn channel"*)
        set_lifecycled_channel air "$5"
        ;;
    "set air artosyn frame_change"*)
        set_lifecycled_frame_change air "$5"
        ;;
    "set air artosyn standby"*)
        set_lifecycled_standby air "$5"
        ;;

# ── GS: WFB-NG ──────────────────────────────────────────────────────────────

    "get gs wfbng gs_channel")
        channel=$(grep wifi_channel /etc/wifibroadcast.cfg | cut -d ' ' -f 3)
        iw list | grep "\[$channel\]" | tr -d '[]' | awk '{print $4 " (" $2 " " $3 ")"}' | sort -n | uniq | head -c -1
        emit_values_cmd list_wifi_channels
        ;;
    "get gs wfbng bandwidth")
        grep ^bandwidth /etc/wifibroadcast.cfg | cut -d ' ' -f 3
        emit_values "20\n40"
        ;;
    "get gs wfbng txpower")
        wifi_txpower=$(grep ^wifi_txpower /etc/wifibroadcast.cfg)
        if [ -z "$wifi_txpower" ]; then
            echo "50"
        else
            read first_card first_card_power < <(
                echo "$wifi_txpower" | cut -d = -f 2 | jq -r '"\(to_entries[0].key) \(to_entries[0].value)"'
            )
            first_card_type=$(udevadm info /sys/class/net/${first_card} | grep -E 'ID_USB_DRIVER=(rtl88xxau_wfb|rtl88x2eu|rtl88x2cu)'| cut -d = -f2)
            case "$first_card_type" in
            "rtl88xxau_wfb") min_phy_txpower=-1000; max_phy_txpower=-3000 ;;
            "rtl88x2eu"|"rtl88x2cu") min_phy_txpower=1000; max_phy_txpower=2900 ;;
            esac
            range=$((max_phy_txpower - min_phy_txpower))
            position=$((first_card_power - min_phy_txpower))
            percentage=$(( (position * 100) / range ))
            echo $percentage
        fi
        emit_values "1\n100"
        ;;
    "get gs wfbng adaptivelink")
        # no adaptive-link on the board (BetaFPV VR04): off
        [ -r /etc/default/adaptive-link ] && . /etc/default/adaptive-link
        if [ x$ADAPTIVE_LINK_ENABLED != x"true" ]; then
           echo "0"
        else
            echo "1"
        fi
        ;;

    "set gs wfbng gs_channel"*)
        channel=$(echo $5 | awk '{print $1}')
        if [ "$GSMENU_VTX_DETECTED" -eq "1" ]; then
            $SSH wifibroadcast cli -s .wireless.channel $channel
            $SSH "(wifibroadcast stop ;wifibroadcast stop; sleep 1;  wifibroadcast start) >/dev/null 2>&1 &"
        fi
        sed -i "s/^wifi_channel =.*/wifi_channel = $channel/" /etc/wifibroadcast.cfg
        /etc/init.d/S98wifibroadcast restart
        ;;
    "set gs wfbng bandwidth"*)
        sed -i "s/^bandwidth = .*/bandwidth = $5/" /etc/wifibroadcast.cfg
        /etc/init.d/S98wifibroadcast restart
        ;;
    "set gs wfbng txpower"*)
        .  /etc/default/wifibroadcast
        wifi_txpower=""
        for nic in $WFB_NICS
        do
            card_type=$(udevadm info /sys/class/net/${nic} | grep -E 'ID_USB_DRIVER=(rtl88xxau_wfb|rtl88x2eu|rtl88x2cu)'| cut -d = -f2)
            case "$card_type" in
            "rtl88xxau_wfb") min_phy_txpower=-1000; max_phy_txpower=-3000 ;;
            "rtl88x2eu"|"rtl88x2cu") min_phy_txpower=1000; max_phy_txpower=2900 ;;
            esac
            range=$((max_phy_txpower - min_phy_txpower))
            percentage=$5
            power_value=$(( min_phy_txpower + (percentage * range) / 100 ))
            [ ! -z "$wifi_txpower" ] && wifi_txpower=$wifi_txpower,
            wifi_txpower=$wifi_txpower" \"$nic\": $power_value"
        done
        if ! grep -A 20 "\[common\]" /etc/wifibroadcast.cfg | grep -q "^wifi_txpower = "; then
            sed -i "/^\[common\]/a\wifi_txpower = {$wifi_txpower}" /etc/wifibroadcast.cfg
        else
            sed -i "s/^wifi_txpower = .*/wifi_txpower = {$wifi_txpower}/" /etc/wifibroadcast.cfg
        fi
        /etc/init.d/S98wifibroadcast restart
        ;;
    "set gs wfbng adaptivelink"*)
        if [ "$5" = "on" ]; then
            [ -f /etc/default/adaptive-link ] && sed -i 's/ADAPTIVE_LINK_ENABLED.*/ADAPTIVE_LINK_ENABLED=true/' /etc/default/adaptive-link
            [ -x /etc/init.d/S98adaptive-link ] && /etc/init.d/S98adaptive-link start
        else
            [ -x /etc/init.d/S98adaptive-link ] && /etc/init.d/S98adaptive-link stop
            [ -f /etc/default/adaptive-link ] && sed -i 's/ADAPTIVE_LINK_ENABLED.*/ADAPTIVE_LINK_ENABLED=false/' /etc/default/adaptive-link
        fi
        ;;

# ── GS: Artosyn ──────────────────────────────────────────────────────────────
# ar8030-lifecycled's HTTP control API, GS unit's own copy -- always local
# (http://127.0.0.1:8899, ar8030-transport-rx's own S98ar8030-transport-rx
# runs it on this same box), so unlike the air-side "artosyn"/"waybeam" pages
# this one is NOT gated on drone detection: it's the ground radio's own local
# state, queryable/settable whether or not the air unit is currently linked.
# No channel here: the air unit owns it (see the Air: Artosyn page). No
# bandwidth either: this ground's TX is the uplink, which stays at the chip
# config's 2.5 MHz (see S98ar8030-transport-rx); the status shows it.

    "get gs artosyn status")
        lifecycled_status_summary gs
        ;;
    "get gs artosyn power")
        get_lifecycled_power gs
        emit_values_cmd list_lifecycled_power_levels gs
        ;;

    "set gs artosyn power"*)
        set_lifecycled_power gs "$5"
        ;;

# ── GS: System ──────────────────────────────────────────────────────────────

    "get gs system rx_codec")
        . /etc/default/pixelpilot
        echo $PIXELPILOT_CODEC
        emit_values "h264\nh265\nauto"
        ;;
    "get gs system rx_mode")
        # No wifibroadcast on the board (BetaFPV VR04): Artosyn is its only link.
        [ -r /etc/default/wifibroadcast ] && . /etc/default/wifibroadcast
        . /etc/default/pixelpilot
        if [ x$PIXELPILOT_RX_MODE = x"artosyn" ]; then
            echo "artosyn"
        elif [ x$WIFIBROADCAST_ENABLED = x"false" ]; then
            echo "apfpv"
        else
            echo "wfb"
        fi
        if [ -r /etc/default/wifibroadcast ]; then
            emit_values "wfb\napfpv\nartosyn"
        else
            emit_values "artosyn"
        fi
        ;;
    "get gs system gs_rendering")
        if builtin_msp_osd; then
            # PixelPilot's own MSP renderer (the VR04): on while its widget is enabled
            grep -q '"type": "MspDisplayPortWidget"' /etc/pixelpilot/osd.json && echo 1 || echo 0
        else
            . /etc/default/msposd
            [ x$MSPOSD_ENABLED = x"false" ] && echo 0 || echo 1
        fi
        ;;
    "get gs system connector")
        # The BetaFPV VR04's panel is on DSI
        if grep -qx connected /sys/class/drm/card*-DSI-*/status 2>/dev/null; then
            echo DSI
            emit_values "DSI"
        else
            echo HDMI
            emit_values "HDMI"
        fi
        ;;
    "get gs system resolution")
        if command -v drm_info > /dev/null; then
            drm_info -j /dev/dri/card0 2>/dev/null | jq -r '."/dev/dri/card0".crtcs[0].mode| .name + "@" + (.vrefresh|tostring)'
            printf '\x1e'
            drm_info -j /dev/dri/card0 2>/dev/null | jq -r '."/dev/dri/card0".connectors[1].modes[] | select(.name | contains("i") | not) | .name + "@" + (.vrefresh|tostring)' | sort | uniq | head -c -1
        else
            # No drm_info (BetaFPV VR04): the connected display's own modes
            # from sysfs (a panel has one), at PixelPilot's refresh rate
            . /etc/default/pixelpilot
            echo "$PIXELPILOT_SCREEN_MODE"
            printf '\x1e'
            for c in /sys/class/drm/card*-*; do
                [ "$(cat "$c/status" 2>/dev/null)" = connected ] && cat "$c/modes"
            done | sort -u | sed "s/\$/@${PIXELPILOT_SCREEN_MODE##*@}/" | head -c -1
        fi
        ;;
    "get gs system video_scale")
        . /etc/default/pixelpilot
        echo $PIXELPILOT_VIDEO_SCALE
        emit_values "0.5 1.0"
        ;;
    "get gs system osd_size")
        # PixelPilot's own OSD, scaled as a whole (--osd-size); medium when unset
        . /etc/default/pixelpilot
        echo ${PIXELPILOT_OSD_SIZE:-medium}
        emit_values "small\nmedium\nlarge"
        ;;
    "get gs system vsync_smoothness")
        # PixelPilot's VsyncLock::kDefaultSmoothness when unset
        . /etc/default/pixelpilot
        echo ${PIXELPILOT_VSYNC_SMOOTHNESS:-4}
        emit_values "0 7"
        ;;
    "get gs system datetime")
        date "+%Y-%m-%d %H:%M %Z"
        ;;
    "get gs system tz_region")
        z=$(tz_current)
        echo "${z%%/*}"
        emit_values "$(tz_regions)"
        ;;
    "get gs system tz_city")
        z=$(tz_current)
        echo "${z#*/}"
        emit_values "$(tz_cities "${z%%/*}")"
        ;;
    # Fan control -- only on boards that ship /usr/bin/gs-fan (VRX Pro);
    # PixelPilot hides these rows elsewhere.
    "get gs system fan_mode")
        gs-fan get mode
        emit_values "auto\nmanual"
        ;;
    "get gs system fan_speed")
        gs-fan get pct
        emit_values "0 100"
        ;;
    # Head tracking -- only on boards that ship /usr/bin/gs-headtrack (VRX
    # Pro); PixelPilot hides the row elsewhere.
    "get gs system headtrack")
        values="off\nvideo link\x1fMoves a gimbal on the drone's air unit."
        case "$(/etc/init.d/S99headtrack output)" in
            video)    echo "video link" ;;
            backpack) echo "ELRS backpack" ;;
            *)        echo "off" ;;
        esac
        [ -x /etc/init.d/S99backpack ] && [ "$(/etc/init.d/S99backpack enabled)" = 1 ] &&
            values="$values\nELRS backpack\x1fMoves channels of your ExpressLRS radio, while its HT Enable is on."
        emit_values "$values"
        ;;
    # ELRS backpack -- only on boards that ship /usr/bin/gs-backpack (VRX
    # Pro); PixelPilot hides the row elsewhere.
    "get gs system backpack")
        /etc/init.d/S99backpack enabled
        ;;
    "get gs system backpack_radio")
        /etc/init.d/S99backpack radio
        ;;
    "get gs system gs_live_colortrans")
        . /etc/default/pixelpilot
        [ x$PIXELPILOT_LIVE_COLORTRANS = x"" ] && echo 0 || echo 1
        ;;
    "get gs system gs_front_buffer")
        . /etc/default/pixelpilot
        [ x$PIXELPILOT_FRONT_BUFFER = x"" ] && echo 0 || echo 1
        ;;
    "get gs system dvr_mode")
        . /etc/default/pixelpilot
        echo $PIXELPILOT_DVR_MODE
        # The re-encode tip follows Record OSD in DVR (on by default on the
        # Artosyn goggles only)
        osd="with the OSD"; [ -z "$PIXELPILOT_DVR_OSD" ] && osd="without the OSD"
        emit_values "raw\x1fThe video exactly as the drone sends it: best quality, no OSD.\nreencode\x1fThe goggles' picture, $osd, encoded again: a little softer than raw.\nboth\x1fRecords both files at once (_raw and _reenc). Needs a fast card: at least V30."
        ;;
    "get gs system dvr_max_size")
        . /etc/default/pixelpilot
        echo $(( $PIXELPILOT_DVR_MAX_SIZE / 100 ))
        emit_values "1 40"
        ;;
    "get gs system dvr_reenc_codec")
        . /etc/default/pixelpilot
        if artosyn_ground; then
            echo $PIXELPILOT_DVR_CODEC
            emit_values "h264"
        else
            echo $PIXELPILOT_DVR_CODEC
            emit_values "h264\nh265"
        fi
        ;;
    "get gs system dvr_reenc_resolution")
        . /etc/default/pixelpilot
        echo $PIXELPILOT_DVR_RESOLUTION
        emit_values "720p\n1080p"
        ;;
    "get gs system dvr_reenc_fps")
        . /etc/default/pixelpilot
        echo $PIXELPILOT_DVR_FPS
        emit_values "30\n60"
        ;;
    "get gs system dvr_reenc_bitrate")
        . /etc/default/pixelpilot
        if artosyn_ground; then
            echo $PIXELPILOT_DVR_BITRATE
            v="5000\n10000\n15000\n20000"
            [ "$PIXELPILOT_DVR_BITRATE" -gt 20000 ] 2>/dev/null && v="$v\n$PIXELPILOT_DVR_BITRATE"
            emit_values "$v"
        else
            echo $PIXELPILOT_DVR_BITRATE
            emit_values "5000\n10000\n15000\n20000\n25000\n30000\n35000\n40000\n45000\n50000"
        fi
        ;;
    "get gs system rec_enabled"*)
        echo 0
        ;;
    "get gs system dvr_osd"*)
        . /etc/default/pixelpilot
        [ x$PIXELPILOT_DVR_OSD = x"" ] && echo 0 || echo 1
        ;;
    "get gs system audio_device"*)
        . /etc/default/pixelpilot
        cur="$PIXELPILOT_AUDIO_DEVICE"
        [ -z "$cur" ] && cur="default"
        echo "$cur"
        # Options: "default" + the card ids from /proc/asound/cards (e.g. rockchiphdmi, HEADSET)
        opts="default"
        for c in $(awk -F'[][]' '/^ *[0-9]+ \[/{gsub(/ /,"",$2); print $2}' /proc/asound/cards); do
            opts="$opts\n$c"
        done
        emit_values "$opts"
        ;;
    "get gs system audio_volume"*)
        . /etc/default/pixelpilot
        v="$PIXELPILOT_AUDIO_VOLUME"
        [ -z "$v" ] && v=100
        echo "$v"
        emit_values "0 100"
        ;;
    "get gs system audio"*)
        . /etc/default/pixelpilot
        [ x$PIXELPILOT_AUDIO = x"" ] && echo 0 || echo 1
        ;;
    "set gs system rx_codec"*)
        sed -i "s/^PIXELPILOT_CODEC=.*/PIXELPILOT_CODEC=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system rx_mode"*)
        EXCLUDE_IFACE="wlan0"
        SSID="${6:-OpenIPC}"
        PASSWORD="${7:-12345678}"
        sed -i "s/^PIXELPILOT_RX_MODE=.*/PIXELPILOT_RX_MODE=\"$5\"/" /etc/default/pixelpilot
        if [ "$5" = "apfpv" ]; then
            # VRX Pro: USB-C port to host mode for the external WiFi card(s)
            [ -x /usr/sbin/usb-host ] && usb-host on 4
            # Leaving artosyn (if it was active): tear the ar8030 RF link back down.
            ifdown ar_net0 2>/dev/null
            # transport-rx + lifecycled, then ar8030d (S97 stop also powers the
            # chip off) -- stop first, then persist the disable
            [ -x /etc/init.d/S98ar8030-transport-rx ] && /etc/init.d/S98ar8030-transport-rx stop
            [ -x /etc/init.d/S97ar8030 ] && /etc/init.d/S97ar8030 stop
            [ -f /etc/default/ar8030 ] && sed -i 's/^AR8030_ENABLED=.*/AR8030_ENABLED=false/' /etc/default/ar8030
            [ -x /etc/init.d/S98adaptive-link ] && /etc/init.d/S98adaptive-link stop
            /etc/init.d/S98wifibroadcast stop
            sed -i 's/WIFIBROADCAST_ENABLED.*/WIFIBROADCAST_ENABLED=false/' /etc/default/wifibroadcast
            [ -f /etc/default/adaptive-link ] && sed -i 's/ADAPTIVE_LINK_ENABLED.*/ADAPTIVE_LINK_ENABLED=false/' /etc/default/adaptive-link
            rmmod 8812eu
            rmmod 88XXau_wfb
            modprobe 8812eu
            modprobe 88XXau_wfb
            cat <<EOF > /etc/wpa_supplicant.apfpv.conf
network={
    ssid="$SSID"
    psk="$PASSWORD"
}

EOF
            WIFI_IFACES=$(ip -o link show | awk -F': ' '{print $2}' | grep '^wlx' | grep -v "^$EXCLUDE_IFACE$")
            INDEX=0
            for IFACE in $WIFI_IFACES; do
cat <<EOF > /etc/network/interfaces.d/$IFACE
$( [ $INDEX -eq 0 ] && echo "auto $IFACE" || echo "#auto $IFACE")
iface $IFACE inet dhcp
  wpa-conf /etc/wpa_supplicant.apfpv.conf
  udhcpc_opts -s /etc/udhcpc/udhcpc.apfpv.script

EOF
            [ $INDEX -eq 0 ] && ifup $IFACE
            INDEX=$((INDEX + 1))
            done
        elif [ "$5" = "wfb" ]; then
            # VRX Pro: USB-C port to host mode for the external WiFi card(s)
            [ -x /usr/sbin/usb-host ] && usb-host on 4
            # Leaving artosyn (if it was active): tear the ar8030 RF link back down.
            ifdown ar_net0 2>/dev/null
            # transport-rx + lifecycled, then ar8030d (S97 stop also powers the
            # chip off) -- stop first, then persist the disable
            [ -x /etc/init.d/S98ar8030-transport-rx ] && /etc/init.d/S98ar8030-transport-rx stop
            [ -x /etc/init.d/S97ar8030 ] && /etc/init.d/S97ar8030 stop
            [ -f /etc/default/ar8030 ] && sed -i 's/^AR8030_ENABLED=.*/AR8030_ENABLED=false/' /etc/default/ar8030
            WIFI_IFACES=$(ip -o link show | awk -F': ' '{print $2}' | grep -E '^wlx' | grep -v "^$EXCLUDE_IFACE$")
            INDEX=0
            for IFACE in $WIFI_IFACES; do
                ifdown $IFACE
                rm /etc/network/interfaces.d/$IFACE
            done
            rmmod 8812eu
            rmmod 88XXau_wfb
            modprobe 8812eu
            modprobe 88XXau_wfb
            sed -i 's/WIFIBROADCAST_ENABLED.*/WIFIBROADCAST_ENABLED=true/' /etc/default/wifibroadcast
            [ -f /etc/default/adaptive-link ] && sed -i 's/ADAPTIVE_LINK_ENABLED.*/ADAPTIVE_LINK_ENABLED=true/' /etc/default/adaptive-link
            [ -x /etc/init.d/S98adaptive-link ] && /etc/init.d/S98adaptive-link start
            /etc/init.d/S98wifibroadcast start
        elif [ "$5" = "artosyn" ]; then
            # wfb-ng/adaptive-link off, same as the apfpv branch above.
            [ -x /etc/init.d/S98adaptive-link ] && /etc/init.d/S98adaptive-link stop
            /etc/init.d/S98wifibroadcast stop
            sed -i 's/WIFIBROADCAST_ENABLED.*/WIFIBROADCAST_ENABLED=false/' /etc/default/wifibroadcast
            [ -f /etc/default/adaptive-link ] && sed -i 's/ADAPTIVE_LINK_ENABLED.*/ADAPTIVE_LINK_ENABLED=false/' /etc/default/adaptive-link
            # Tear down any apfpv wlx interfaces, same as the wfb branch above.
            WIFI_IFACES=$(ip -o link show | awk -F': ' '{print $2}' | grep -E '^wlx' | grep -v "^$EXCLUDE_IFACE$")
            for IFACE in $WIFI_IFACES; do
                ifdown $IFACE
                rm -f /etc/network/interfaces.d/$IFACE
            done
            # VRX Pro: USB-C port back to gadget mode, no external cards needed
            [ -x /usr/sbin/usb-host ] && usb-host off
            # Bring the ar8030 RF link up: AR8030_ENABLED gates S97ar8030's
            # GPIO/firmware-push sequence (see files/etc/init.d/S97ar8030).
            # ar_net0, the TUN bridge to the air unit's REST API
            # (192.168.100.1), comes up with the link: lifecycled's
            # hooks.d/connected/30-ifup.sh. An ifup here, before the link, ran
            # ar8030-tun into a chip still starting up; it quit at once and
            # the stale "configured" turned the hook's ifup into a no-op.
            [ -f /etc/default/ar8030 ] && sed -i 's/^AR8030_ENABLED=.*/AR8030_ENABLED=true/' /etc/default/ar8030
            [ -x /etc/init.d/S97ar8030 ] && /etc/init.d/S97ar8030 restart
            [ -x /etc/init.d/S98ar8030-transport-rx ] && /etc/init.d/S98ar8030-transport-rx restart
        fi
        ;;
    "set gs system gs_rendering"*)
        if builtin_msp_osd; then
            # msposd stays off here: it would take UDP 14551 from the widget (S98 starts
            # first). PixelPilot reads osd.json when it starts, so this applies from the
            # next start, like the resolution. Both layouts, the developer one too.
            for f in /etc/pixelpilot/osd.json /etc/pixelpilot/osd-developer.json; do
                [ -f "$f" ] || continue
                if [ "$5" = "off" ]; then
                    sed -i 's/"type": "MspDisplayPortWidget"/"type": "---MspDisplayPortWidget"/' "$f"
                else
                    sed -i 's/"type": "---MspDisplayPortWidget"/"type": "MspDisplayPortWidget"/' "$f"
                fi
            done
        elif [ "$5" = "off" ]; then
            /etc/init.d/S98msposd stop
            sed -i 's/MSPOSD_ENABLED.*/MSPOSD_ENABLED=false/' /etc/default/msposd
        else
            sed -i 's/MSPOSD_ENABLED.*/MSPOSD_ENABLED=true/' /etc/default/msposd
            /etc/init.d/S98msposd start
        fi
        ;;
    "set gs system connector"*)             : ;;
    "set gs system resolution"*)
        sed -i "s/^PIXELPILOT_SCREEN_MODE=.*/PIXELPILOT_SCREEN_MODE=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system video_scale"*)
        sed -i "s/^PIXELPILOT_VIDEO_SCALE=.*/PIXELPILOT_VIDEO_SCALE=$5/" /etc/default/pixelpilot
        ;;
    "set gs system osd_size"*)
        # PixelPilot applies it live; this keeps it for the next start (older
        # copies of the file have no such line: append it)
        if grep -q '^PIXELPILOT_OSD_SIZE=' /etc/default/pixelpilot; then
            sed -i "s/^PIXELPILOT_OSD_SIZE=.*/PIXELPILOT_OSD_SIZE=$5/" /etc/default/pixelpilot
        else
            echo "PIXELPILOT_OSD_SIZE=$5" >> /etc/default/pixelpilot
        fi
        ;;
    "set gs system vsync_smoothness"*)
        # PixelPilot applies it live; this keeps it for the next start (older
        # copies of the file have no such line: append it)
        if grep -q '^PIXELPILOT_VSYNC_SMOOTHNESS=' /etc/default/pixelpilot; then
            sed -i "s/^PIXELPILOT_VSYNC_SMOOTHNESS=.*/PIXELPILOT_VSYNC_SMOOTHNESS=$5/" /etc/default/pixelpilot
        else
            echo "PIXELPILOT_VSYNC_SMOOTHNESS=$5" >> /etc/default/pixelpilot
        fi
        ;;
    "set gs system developer"*)
        # The menu's developer mode (Enter 7x on System -> Version turns it on,
        # System -> Developer Mode off): PixelPilot applies it at once, this
        # keeps it for the next start (pixelpilot.sh passes --developer while
        # PIXELPILOT_DEVELOPER is set). PixelPilot also switches to the developer
        # OSD layout osd-developer.json next to osd.json, where there is one.
        # Its current state PixelPilot knows itself.
        v=""
        [ "$5" = "on" ] && v=1
        if grep -q '^PIXELPILOT_DEVELOPER=' /etc/default/pixelpilot; then
            sed -i "s/^PIXELPILOT_DEVELOPER=.*/PIXELPILOT_DEVELOPER=\"$v\"/" /etc/default/pixelpilot
        else
            echo "PIXELPILOT_DEVELOPER=\"$v\"" >> /etc/default/pixelpilot
        fi
        ;;
    "set gs system tz_region"*)
        z=$(tz_current)
        # keep the zone when the region didn't change; else its first city
        if [ "${z%%/*}" != "$5" ]; then
            tz_set "$5/$(tz_cities "$5" | head -n 1)"
        fi
        ;;
    "set gs system tz_city"*)
        z=$(tz_current)
        tz_set "${z%%/*}/$5"
        ;;
    "set gs system fan_mode"*)
        gs-fan set mode "$5"
        ;;
    "set gs system fan_speed"*)
        gs-fan set pct "$5"
        ;;
    "set gs system headtrack"*)
        case "$5" in
            "video link")    /etc/init.d/S99headtrack output video ;;
            "ELRS backpack") /etc/init.d/S99headtrack output backpack ;;
            *)               /etc/init.d/S99headtrack output off ;;
        esac
        ;;
    # PixelPilot leaves the phrase in this file: not on a command line, which it
    # would log.
    "set gs system backpack_phrase"*)
        /etc/init.d/S99backpack phrase < /run/backpack.phrase
        rc=$?
        rm -f /run/backpack.phrase
        exit $rc
        ;;
    "set gs system backpack"*)
        if [ "$5" = "on" ]; then
            wifi_antenna_blocked && wifi_antenna_refuse
            /etc/init.d/S99backpack enable
        else
            /etc/init.d/S99backpack disable
        fi
        ;;
    "set gs system gs_live_colortrans"*)
        if [ "$5" = "on" ]
        then
            sed -i "s/^PIXELPILOT_LIVE_COLORTRANS=.*/PIXELPILOT_LIVE_COLORTRANS=\"--live-colortrans\"/" /etc/default/pixelpilot
        else
            sed -i "s/^PIXELPILOT_LIVE_COLORTRANS=.*/PIXELPILOT_LIVE_COLORTRANS=\"\"/" /etc/default/pixelpilot
        fi
        ;;
    "set gs system gs_front_buffer"*)
        if [ "$5" = "on" ]
        then
            sed -i "s/^PIXELPILOT_FRONT_BUFFER=.*/PIXELPILOT_FRONT_BUFFER=\"--front-buffer\"/" /etc/default/pixelpilot
        else
            sed -i "s/^PIXELPILOT_FRONT_BUFFER=.*/PIXELPILOT_FRONT_BUFFER=\"\"/" /etc/default/pixelpilot
        fi
        ;;
    "set gs system rec_enabled"*)
        if [ "$5" = "off" ]; then
            : #noop
        else
            : #noop
        fi
        ;;
    "set gs system dvr_mode"*)
        sed -i "s/^PIXELPILOT_DVR_MODE=.*/PIXELPILOT_DVR_MODE=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_max_size"*)
        sed -i "s/^PIXELPILOT_DVR_MAX_SIZE=.*/PIXELPILOT_DVR_MAX_SIZE=\"$(( $5 * 100 ))\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_reenc_resolution"*)
        sed -i "s/^PIXELPILOT_DVR_RESOLUTION=.*/PIXELPILOT_DVR_RESOLUTION=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_reenc_codec"*)
        sed -i "s/^PIXELPILOT_DVR_CODEC=.*/PIXELPILOT_DVR_CODEC=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_reenc_fps"*)
        sed -i "s/^PIXELPILOT_DVR_FPS=.*/PIXELPILOT_DVR_FPS=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_reenc_bitrate"*)
        sed -i "s/^PIXELPILOT_DVR_BITRATE=.*/PIXELPILOT_DVR_BITRATE=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system dvr_osd"*)
        if [ "$5" = "on" ]; then
            sed -i "s/^PIXELPILOT_DVR_OSD=.*/PIXELPILOT_DVR_OSD=\"--dvr-osd\"/" /etc/default/pixelpilot
        else
            sed -i "s/^PIXELPILOT_DVR_OSD=.*/PIXELPILOT_DVR_OSD=\"\"/" /etc/default/pixelpilot
        fi
        ;;
    "set gs system audio_device"*)
        val="$5"
        [ "$val" = "default" ] && val=""
        sed -i "s|^PIXELPILOT_AUDIO_DEVICE=.*|PIXELPILOT_AUDIO_DEVICE=\"$val\"|" /etc/default/pixelpilot
        ;;
    "set gs system audio_volume"*)
        sed -i "s/^PIXELPILOT_AUDIO_VOLUME=.*/PIXELPILOT_AUDIO_VOLUME=\"$5\"/" /etc/default/pixelpilot
        ;;
    "set gs system audio"*)
        if [ "$5" = "on" ]; then
            sed -i "s/^PIXELPILOT_AUDIO=.*/PIXELPILOT_AUDIO=\"--audio\"/" /etc/default/pixelpilot
        else
            sed -i "s/^PIXELPILOT_AUDIO=.*/PIXELPILOT_AUDIO=\"\"/" /etc/default/pixelpilot
        fi
        ;;

# ── GS: APFPV ───────────────────────────────────────────────────────────────

    "get gs apfpv ssid")
        grep ssid /etc/wpa_supplicant.apfpv.conf  | cut -d \" -f 2
        ;;
    "get gs apfpv password")
        grep psk /etc/wpa_supplicant.apfpv.conf  | cut -d \" -f 2
        ;;
    "get gs apfpv wlx"*)
        grep -q "^auto $4" /etc/network/interfaces.d/$4 && echo 1 || echo 0
        ;;
    "get gs apfpv status wlx"*)
        iw dev $5 link | grep -q "Not connected." && echo Disconnected || echo Connected
        ;;

    "set gs apfpv ssid"*)
        if [ "$GSMENU_VTX_DETECTED" -eq "1" ]; then
            $SSH 'fw_setenv wlanssid "'$5'"'
            $SSH '(hostapd_cli -i wlan0 set ssid "'$5'"; hostapd_cli -i wlan0 reload)  >/dev/null 2>&1 &'
        fi
        sed -i "s/ssid=.*/ssid=\""$5"\"/" /etc/wpa_supplicant.apfpv.conf
        WIFI_IFACES=$(ip -o link show | awk -F': ' '{print $2}' | grep '^wlx')
        INDEX=0
        for IFACE in $WIFI_IFACES; do
            if [ $($0 get gs apfpv $IFACE) = 1 ]; then
                ifdown $IFACE
                sleep 1
                ifup $IFACE
            fi
            INDEX=$((INDEX + 1))
        done
        ;;
    "set gs apfpv password"*)
        if [ "$GSMENU_VTX_DETECTED" -eq "1" ]; then
            $SSH 'fw_setenv wlanpass "'$5'"'
            $SSH '(hostapd_cli -i wlan0 set wpa_passphrase "'$5'"; hostapd_cli -i wlan0 reload)  >/dev/null 2>&1 &'
        fi
        sed -i "s/psk=.*/psk=\""$5"\"/" /etc/wpa_supplicant.apfpv.conf
        WIFI_IFACES=$(ip -o link show | awk -F': ' '{print $2}' | grep '^wlx')
        INDEX=0
        for IFACE in $WIFI_IFACES; do
            if [ $($0 get gs apfpv $IFACE) = 1 ]; then
                ifdown $IFACE
                sleep 1
                ifup $IFACE
            fi
            INDEX=$((INDEX + 1))
        done
        ;;
    "set gs apfpv wlx"*)
        if [ $5 = "on" ]; then
            sed -i "s/^#auto/auto/" /etc/network/interfaces.d/$4
            ifup $4
        else
            sed -i "s/^auto/#auto/" /etc/network/interfaces.d/$4
            ifdown $4
            DRV_PATH=$(readlink -f /sys/class/net/$4/device/driver 2>/dev/null || true)
            DEV_PATH=$(readlink -f /sys/class/net/$4/device 2>/dev/null || true)
            DRV_NAME=$(basename "$DRV_PATH")
            DEV_NAME=$(basename "$DEV_PATH")
            echo -n "$DEV_NAME" > /sys/bus/usb/drivers/$DRV_NAME/unbind >/dev/null
            sleep 1
            echo -n "$DEV_NAME" > /sys/bus/usb/drivers/$DRV_NAME/bind >/dev/null
            sleep 1
        fi
        ;;
    "set gs apfpv reset")
        for CONN in /etc/network/interfaces.d/wlx*; do
            ifdown $(basename $CONN)
            rm $CONN
        done
        ;;

# ── GS: WiFi ────────────────────────────────────────────────────────────────

    "get gs wifi hotspot")
        if [ -f /etc/wpa_supplicant.hotspot.conf ] && ip addr show wlan0 2>/dev/null | grep -q "inet "; then
            echo 1
        else
            echo 0
        fi
        ;;
    "get gs wifi wlan")
        [ ! -d /sys/class/net/wlan0 ] && { echo 0; exit 0; }
        # Hotspot uses wlan0 in AP mode — not a managed client connection
        [ -f /etc/wpa_supplicant.hotspot.conf ] && { echo 0; exit 0; }
        iw dev wlan0 link 2>/dev/null | grep -q "^Connected" && echo 1 || echo 0
        ;;
    "get gs wifi ssid")
        [ ! -d /sys/class/net/wlan0 ] && { echo -n ""; exit 0; }
        [ -f /etc/wpa_supplicant.hotspot.conf ] && { echo -n ""; exit 0; }
        iw dev wlan0 link 2>/dev/null | awk '/SSID:/ { sub(/.*SSID: /, ""); print; exit }'
        ;;
    "get gs wifi password")
        if [ -f /etc/wpa_supplicant.conf ]; then
            grep psk /etc/wpa_supplicant.conf | cut -d = -f 2 | cut -d \" -f 2
        else
            echo -n ""
        fi
        ;;
    "get gs wifi IP")
        ip -4 addr show | grep "inet " | awk '{print $2}'
        ;;
    "get gs wifi savednetworks")
        # Read saved networks from wpa_supplicant.conf (multi-stanza, one per known network)
        if [ -f /etc/wpa_supplicant.conf ]; then
            awk -F'"' '
                /ssid=/  { ssid=$2 }
                /psk=/   { psk=$2  }
                /}/      {
                    if (ssid != "" && psk != "") {
                        s = ssid; gsub(/:/, "\\:", s)
                        print s ":" psk
                    }
                    ssid=""; psk=""
                }
            ' /etc/wpa_supplicant.conf
        fi
        ;;
    "get gs wifi networks")
        [ ! -d /sys/class/net/wlan0 ] && exit 0
        # Unconfirmed antenna: only the virtual confirm entry, and no scan
        wifi_antenna_blocked && { echo "$WIFI_ACK_SSID:WPA:100"; exit 0; }
        ip link set wlan0 up 2>/dev/null || true
        # Trigger a fresh scan via iw and parse the BSS list
        iw dev wlan0 scan 2>/dev/null | awk '
            BEGIN { ssid=""; sec="--"; sig_pct=0 }
            /^BSS / {
                if (ssid != "") {
                    s = ssid; gsub(/:/, "\\:", s)
                    printf "%s:%s:%d\n", s, sec, sig_pct
                }
                ssid=""; sec="--"; sig_pct=0
            }
            /SSID: / {
                idx = index($0, "SSID: ")
                if (idx > 0) ssid = substr($0, idx + 6)
            }
            /signal: / {
                sig = $2 + 0
                sig_pct = int(2 * (sig + 100))
                if (sig_pct < 0) sig_pct = 0
                if (sig_pct > 100) sig_pct = 100
            }
            /RSN:/ || /WPA:/ { sec = "WPA" }
            END {
                if (ssid != "") {
                    s = ssid; gsub(/:/, "\\:", s)
                    printf "%s:%s:%d\n", s, sec, sig_pct
                }
            }
        ' || true
        ;;
    "set gs wifi connect"*)
        [ ! -d /sys/class/net/wlan0 ] && exit 0
        SSID="$5"
        PASSWORD="$6"
        if [ "$SSID" = "$WIFI_ACK_SSID" ]; then
            if [ "$(echo "$PASSWORD" | tr a-z A-Z)" = "YES" ]; then
                touch "$WIFI_ACK"; sync
                exit 0
            fi
            wifi_antenna_refuse
        fi
        wifi_antenna_blocked && wifi_antenna_refuse
        wifi_from_backpack
        # Save/update this network in the persistent multi-network conf
        wpa_conf_update_network "$SSID" "$PASSWORD"
        # Tear down hotspot if active
        if [ -f /etc/wpa_supplicant.hotspot.conf ]; then
            ifdown wlan0 2>/dev/null || true
            rm -f /etc/wpa_supplicant.hotspot.conf
        fi
        # Write a single-network conf so wpa_supplicant only connects to the target
        if [ -z "$PASSWORD" ]; then
            printf 'network={\n    ssid="%s"\n    key_mgmt=NONE\n}\n' "$SSID" > /etc/wpa_supplicant.conf.single
        else
            printf 'network={\n    ssid="%s"\n    psk="%s"\n}\n' "$SSID" "$PASSWORD" > /etc/wpa_supplicant.conf.single
        fi
        # Swap in single-network conf, reconnect, then restore full conf
        # (wpa_supplicant reads conf at startup only; stays on target after restore)
        cp /etc/wpa_supplicant.conf /etc/wpa_supplicant.conf.bak 2>/dev/null || true
        cp /etc/wpa_supplicant.conf.single /etc/wpa_supplicant.conf
        printf 'auto wlan0\niface wlan0 inet dhcp\n    wpa-conf /etc/wpa_supplicant.conf\n' > /etc/network/interfaces.d/wlan0
        ifdown wlan0 2>/dev/null || true
        ifup wlan0
        # Restore full multi-network conf on disk (wpa_supplicant keeps in-memory config)
        [ -f /etc/wpa_supplicant.conf.bak ] && mv /etc/wpa_supplicant.conf.bak /etc/wpa_supplicant.conf
        rm -f /etc/wpa_supplicant.conf.single
        ;;
    "set gs wifi disconnect"*)
        [ ! -d /sys/class/net/wlan0 ] && exit 0
        ifdown wlan0 2>/dev/null || true
        # Remove interfaces entry to disable auto-reconnect at boot
        rm -f /etc/network/interfaces.d/wlan0
        ;;
    "set gs wifi forget"*)
        # Forget/remove the saved network ($5 = SSID). If it's the network we're
        # currently on, tear the connection down first (as with disconnect).
        [ -z "$5" ] && exit 0
        if [ -d /sys/class/net/wlan0 ]; then
            current=$(iw dev wlan0 link 2>/dev/null | awk '/SSID:/ { sub(/.*SSID: /, ""); print; exit }')
            if [ "$current" = "$5" ]; then
                ifdown wlan0 2>/dev/null || true
                rm -f /etc/network/interfaces.d/wlan0
            fi
        fi
        wpa_conf_remove_network "$5"
        ;;
    "set gs wifi wlan"*)
        [ ! -d /sys/class/net/wlan0 ] && exit 0
        if [ "$5" = "on" ]; then
            wifi_antenna_blocked && wifi_antenna_refuse
            wifi_from_backpack
            # Tear down hotspot if active
            if [ -f /etc/wpa_supplicant.hotspot.conf ]; then
                ifdown wlan0 2>/dev/null || true
                rm -f /etc/wpa_supplicant.hotspot.conf
            fi
            wpa_conf_update_network "$6" "$7"
            printf 'auto wlan0\niface wlan0 inet dhcp\n    wpa-conf /etc/wpa_supplicant.conf\n' > /etc/network/interfaces.d/wlan0
            ifdown wlan0 2>/dev/null || true
            ifup wlan0
        else
            ifdown wlan0 2>/dev/null || true
            rm -f /etc/network/interfaces.d/wlan0
        fi
        ;;
    "set gs wifi hotspot"*)
        [ ! -d /sys/class/net/wlan0 ] && exit 0
        if [ "$5" = "on" ]; then
            wifi_antenna_blocked && wifi_antenna_refuse
            wifi_from_backpack
            [ -f /etc/wpa_supplicant.hotspot.conf ] && ip addr show wlan0 2>/dev/null | grep -q "inet " && exit 0  # already on, nothing to do
            ifdown wlan0 2>/dev/null || true
            rm -f /etc/network/interfaces.d/wlan0
            cat <<EOF > /etc/wpa_supplicant.hotspot.conf
network={
    mode=2
    frequency=2412
    ssid="OpenIPC GS"
    psk="12345678"
}
EOF
            cat <<EOF > /etc/network/interfaces.d/wlan0
iface wlan0 inet static
    address 192.168.4.1
    netmask 255.255.255.0
    post-up udhcpd -S
    pre-down killall -q udhcpd
    wpa-conf /etc/wpa_supplicant.hotspot.conf
EOF
            ifup wlan0
        else
            [ ! -f /etc/wpa_supplicant.hotspot.conf ] && exit 0  # already off, nothing to do
            ifdown wlan0 2>/dev/null || true
            rm -f /etc/network/interfaces.d/wlan0
            rm -f /etc/wpa_supplicant.hotspot.conf
        fi
        ;;

# ── GS: Version page (PixelPilot reads the ground's /etc/os-release itself) ──

    "get gs version air")
        # The air unit's /etc/os-release, or nothing when it doesn't answer (the
        # page then leaves the air section out). The ping first, so without a
        # link the page opens after a second, not ssh's 10 s connect timeout.
        ping -c 1 -W 1 "$REMOTE_IP" >/dev/null 2>&1 && $SSH cat /etc/os-release 2>/dev/null
        true
        ;;

# ── GS: Main page (info labels) ─────────────────────────────────────────────

    "get gs main Channel")
        gsmenu.sh get gs wfbng gs_channel | head -1
        ;;
    "get gs main HDMI-OUT")
        gsmenu.sh get gs system resolution | head -1
        ;;
    "get gs main Version")
        . /etc/os-release
        echo $PRETTY_NAME $VERSION
        ;;
    "get gs main Disk")
        df -h /media/dvr | awk 'NR==2 {print $2, $4, $5}' | while read -r size avail pcent
        do
            echo -e "\n   Size: $size\n   Available: $avail\n   Pct: $pcent\c"
            exit 0
        done
        ;;
    "get gs main WFB_NICS")
        . /etc/default/wifibroadcast
        echo $WFB_NICS
        ;;

# ── Buttons / Actions ───────────────────────────────────────────────────────

    "button air actions Reboot")
        $SSH 'reboot &'
        ;;
    "button gs actions Reboot")
        reboot
        ;;
    # Factory reset (Actions, behind PixelPilot's confirm dialog; the output
    # shows in its window). firstboot puts the unit's settings back to its
    # firmware's and reboots it. On the air unit it runs detached: the P1's
    # and the Ascent's forced reboot drops this session without closing it,
    # and $SSH's time limit must not stop a reset still under way. What it
    # printed in its first 3 s comes back, unless the unit is rebooting by then.
    "button air actions Factory reset")
        $SSH true 2>/dev/null || { echo "The drone is not reachable."; exit 1; }
        out=$($SSH '(firstboot; echo "firstboot: exit $?") </dev/null >/tmp/firstboot.log 2>&1 &
            sleep 3; cat /tmp/firstboot.log' 2>/dev/null)
        [ -n "$out" ] && echo "$out"
        case "$out" in
        *"firstboot: exit "[1-9]*)
            echo "The drone's firmware did not reset its settings: an older image may not support it (BetaFPV P1: update it first)."
            exit 1
            ;;
        esac
        echo "The drone reboots with its default settings."
        ;;
    "button gs actions Factory reset")
        firstboot
        ;;
    "search channel")
        echo "Not implmented"
        echo "Not implmented" >&2
        exit 1
        ;;

# ── Unknown command ──────────────────────────────────────────────────────────

    *)
        echo "Unknown $@"
        exit 1
        ;;
esac
rc=$?

case "$1" in
    set|button) sync ;;
esac

case $rc in
    0) ;;
    1) exit 0 ;;
    *) exit $rc ;;
esac
