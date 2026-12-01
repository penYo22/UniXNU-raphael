#!/bin/sh
# WSL: sample frame submission and presentation counters plus compositor CPU and GPU state.
#   fps.sh [SECONDS]   (default 10; swipe on the phone while it runs)
set -eu
U=$(dirname "$0")/../usblink.sh
N=${1:-10}
case "$N" in
	[1-9]|[1-5][0-9]|60) ;;
	*) echo "usage: $0 [1-60 seconds]" >&2; exit 2 ;;
esac
sample=$(sh "$U" ssh "set -e
S=/var/jb/usr/sbin/sysctl
boot=\$(\$S -n kern.bootsessionuuid)
\$S -n kern.sweet_fb
sleep $N
\$S -n kern.sweet_fb
test \"\$boot\" = \"\$(\$S -n kern.bootsessionuuid)\"
ps -A -o %cpu,comm | grep -e backboardd -e SpringBoard | grep -v grep || :
\$S -n kern.sweet_gpu")
printf '%s\n' "$sample" | awk -v seconds="$N" -f "$(dirname "$0")/fps.awk"
