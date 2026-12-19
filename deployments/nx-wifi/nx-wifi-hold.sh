#!/bin/bash -p
# Set the interface in this root-owned service script at install time.
set -u
unset BASH_ENV ENV
export LC_ALL=C
umask 077
readonly iface=@IFACE@ lease=35

fail() { printf 'nx-wifi-hold: %s\n' "$2" >&2; exit "$1"; }

# Compare each byte so short lines and embedded NULs fail immediately.
next_hold() {
  local expected byte remaining rc
  for expected in h o l d $'\n'; do
    remaining=$((deadline - SECONDS))
    (( remaining > 0 )) || fail 75 'heartbeat timed out'
    if IFS= read -r -d '' -n 1 -t "$remaining" byte; then
      [[ $byte == "$expected" ]] || fail 65 'invalid heartbeat'
    else
      rc=$?
      (( rc <= 128 && SECONDS < deadline )) || fail 75 'heartbeat timed out'
      [[ $expected == h ]] || fail 65 'incomplete heartbeat'
      exit 0
    fi
  done
  deadline=$((SECONDS + lease))
}

wifi() {
  /usr/bin/timeout -k 1 3 /usr/sbin/iw dev "$iface" "$@" </dev/null 9>&-
}

read_power() {
  local reply
  reply=$(wifi get power_save) || return 1
  case "$reply" in
    'Power save: on') power=on ;;
    'Power save: off') power=off ;;
    *) return 1 ;;
  esac
}

set_verified() {
  wifi set power_save "$1" >/dev/null && read_power && [[ $power == "$1" ]]
}

restore() {
  local status=$?
  trap '' HUP INT TERM PIPE
  if ! set_verified on; then
    /usr/bin/logger -p daemon.err -t nx-wifi-hold -- "Failed to restore power_save on for $iface"
    fail 74 'failed to restore power_save on'
  fi
  exit "$status"
}

(( EUID == 0 )) || fail 77 'requires root'
deadline=$((SECONDS + lease))
next_hold
# Every instance runs this same root-owned file, even on a read-only mount.
exec 9<"$0" || fail 73 'cannot open lock'
/usr/bin/flock -n 9 || fail 75 'another session holds the lock'
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 141' PIPE
read_power || fail 69 'cannot read initial power_save state'
if [[ $power == on ]]; then
  trap restore EXIT
  set_verified off || fail 69 'cannot disable power_save'
fi
printf 'ready\n' || exit 74
while :; do
  next_hold
  read_power || fail 69 'cannot verify power_save'
  [[ $power == off ]] || set_verified off || fail 69 'cannot reassert power_save off'
done
