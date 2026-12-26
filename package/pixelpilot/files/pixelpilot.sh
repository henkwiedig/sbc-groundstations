#!/bin/sh

while true
do
  test -r /etc/default/pixelpilot && . /etc/default/pixelpilot
  # Receiver mode artosyn: the video comes from ar8030-transport-rx's frame-shm
  # ring (S98ar8030-transport-rx starts rx with -R gnd_frames), not RTP on the
  # UDP port. Here and not in /etc/default/pixelpilot, whose gsmenu-edited
  # overlay copies would keep an older image's arguments.
  FRAME_SHM=""
  [ "$PIXELPILOT_RX_MODE" = "artosyn" ] && FRAME_SHM="--frame-shm gnd_frames --frame-shm-audio gnd_audio"
  # The menu's Smoothness level (gsmenu.sh), same reason.
  SMOOTHNESS=""
  [ -n "$PIXELPILOT_VSYNC_SMOOTHNESS" ] && SMOOTHNESS="--vsync-lock-smoothness $PIXELPILOT_VSYNC_SMOOTHNESS"
  # The menu's OSD Size (gsmenu.sh), same reason.
  OSD_SIZE=""
  [ -n "$PIXELPILOT_OSD_SIZE" ] && OSD_SIZE="--osd-size $PIXELPILOT_OSD_SIZE"
  # The menu's developer mode (gsmenu.sh), same reason. PixelPilot then also
  # shows the developer OSD layout osd-developer.json next to the --osd-config
  # osd.json, where there is one (Artosyn goggles: board/common/artosyn-osd).
  DEVELOPER=""
  [ -n "$PIXELPILOT_DEVELOPER" ] && DEVELOPER="--developer"
  # The ELRS backpack (S99backpack) passes the radio's DVR switch on as the armed
  # flag of a MAVLink heartbeat. Only while it is on: a flight controller's own
  # heartbeats would start recordings too.
  BACKPACK_ENABLED=0
  test -r /etc/default/backpack && . /etc/default/backpack
  BACKPACK=""
  [ "$BACKPACK_ENABLED" = 1 ] && BACKPACK="--mavlink-dvr-on-arm"
  /usr/bin/pixelpilot $PIXELPILOT_ARGS $FRAME_SHM $SMOOTHNESS $OSD_SIZE $DEVELOPER $BACKPACK "$@"
  rc=$?
  if [ $rc = 2 -o $rc = 143 -o $rc = 137 ]
  then
    echo "Pixelpilot exited: $rc, skip restart ...."
    exit 2
  fi
  echo "Pixelpilot exited: $rc, restart ...."
  sleep 1
done