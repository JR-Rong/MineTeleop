#!/bin/bash -p
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
umask 022

die() { printf 'nx-wifi-install: %s\n' "$*" >&2; exit 1; }
(( EUID == 0 )) || die 'requires root'
temporary=false
if [[ ${1:-} == --temporary ]]; then temporary=true; shift; fi
[[ $# == 3 ]] || die 'usage: install.sh [--temporary] <vehicle_id> <ifname> <account>'
vehicle=$1 iface=$2 account=$3
[[ $vehicle =~ ^[A-Za-z0-9_-]{1,64}$ ]] || die 'invalid vehicle ID'
[[ $iface =~ ^[A-Za-z0-9_][A-Za-z0-9_.-]{0,14}$ ]] || die 'invalid interface'
[[ $account =~ ^[A-Za-z_][A-Za-z0-9_.-]{0,31}$ ]] && id -u -- "$account" >/dev/null || die 'invalid account'
[[ -x /usr/bin/flock && -x /usr/bin/logger ]] || die 'requires flock and logger'
power=$(/usr/bin/timeout -k 1 3 /usr/sbin/iw dev "$iface" get power_save) || die 'cannot query power_save'
[[ $power == 'Power save: on' || $power == 'Power save: off' ]] || die 'unknown power_save state'

name=mine-teleop-nx-wifi
if $temporary; then
  units=/run/systemd/system
  helper=/run/$name-hold
else
  units=/etc/systemd/system
  helper=/usr/local/libexec/$name
fi
unused() { [[ ! -e $1 && ! -L $1 ]] || die "refusing to replace $1"; }
unused "/run/$name"
unused "$helper"
paths=$(systemd-analyze unit-paths)
while IFS= read -r path; do
  for unit in "$name.socket" "$name@.service"; do
    unused "$path/$unit"
    unused "$path/$unit.d"
  done
  unused "$path/sockets.target.wants/$name.socket"
done <<< "$paths"

cd -- "$(dirname -- "$0")"
mkdir -p -- "$units" "${helper%/*}"
if ! $temporary; then
  for dir in /usr/local /usr/local/libexec; do
    [[ -O $dir && ! -L $dir && $(stat -c %a "$dir") =~ ^[0-7]*[0145][0145]$ ]] || die "unsafe helper directory $dir"
  done
fi
created=() staging= activated=false
rollback() {
  if $activated; then systemctl stop "$name.socket" || true; fi
  rm -f -- "$staging" "${created[@]}"
  systemctl daemon-reload || true
}
trap rollback EXIT
render() {
  staging=$(mktemp "$2.XXXXXX")
  sed -e "s|@IFACE@|$iface|g" -e "s|@VEHICLE@|$vehicle|g" \
      -e "s|@ACCOUNT@|$account|g" -e "s|@HELPER@|$helper|g" "$1" > "$staging"
  chmod "$3" "$staging"
  ln -T -- "$staging" "$2"
  created+=("$2")
  rm -- "$staging"
  staging=
}
render nx-wifi-hold.sh "$helper" 0700
render "$name@.service" "$units/$name@.service" 0644
render "$name.socket" "$units/$name.socket" 0644
systemd-analyze verify "$units/$name.socket" "$units/$name@.service"
systemctl daemon-reload
systemctl start "$name.socket"
activated=true
if ! $temporary; then systemctl enable "$name.socket"; fi
trap - EXIT
printf 'Listening on /run/%s/%s.sock for %s (%s)\n' "$name" "$vehicle" "$account" "$iface"
