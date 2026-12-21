# SPDX-License-Identifier: GPL-2.0
set -u
apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends pipewire pipewire-pulse wireplumber pulseaudio-utils sox >/dev/null 2>&1
export XDG_RUNTIME_DIR=/run/u; mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
mkfifo /tmp/out
mkdir -p ~/.config/pipewire/pipewire.conf.d
cat > ~/.config/pipewire/pipewire.conf.d/linoxs.conf <<'C'
context.modules = [
 { name = libpipewire-module-pipe-tunnel
   args = { tunnel.mode = sink pipe.filename = "/tmp/out"
            audio.format = F32LE audio.rate = 48000 audio.channels = 2 audio.position = [ FL FR ]
            node.name = linoxs-out node.description = "The Mac" } } ]
C
pipewire >/tmp/pw.log 2>&1 & sleep 0.5
wireplumber >/tmp/wp.log 2>&1 & pipewire-pulse >/tmp/pp.log 2>&1 & sleep 1.5
( dd if=/tmp/out bs=65536 iflag=fullblock count=6 of=/tmp/got 2>/dev/null; echo read-done ) &
sox -n -r 48000 -c 2 -b 16 /tmp/tone.wav synth 2 sine 440 vol 0.5
pactl info | grep -i 'server name\|default sink'
t=$(date +%s%N); paplay /tmp/tone.wav; echo "paplay status $? in $(( ($(date +%s%N) - t) / 1000000 )) ms"
sleep 1; kill %1 %2 %3 2>/dev/null
ls -l /tmp/got
od -A n -t f4 -v /tmp/got | tr -s ' ' '\n' | awk 'NF { n++; if (n % 2) { v = $1 + 0; if (v > m) m = v; if (p < 0 && v >= 0) z++; if (v != 0 && !f) f = n; p = v } } END { printf "samples per channel %d, first sound at %d, peak %.3f, rises %d, so %.0f Hz\n", n/2, f/2, m, z, z * 48000 / (n/2 - f/2) }'
tail -3 /tmp/pw.log /tmp/wp.log
